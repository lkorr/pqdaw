// IS.4: the circuit view as nested islands (arrange_islands.cpp, ground_islands.cpp; the arranger and the outline alone:
// test_island_arrange.cpp, test_island_outline.cpp).
//   - the model is the lowered graph's for every fixture project: nothing is lost by drawing it another way
//   - an island is inside the one around it, two beside each other do not touch, and each holds its blocks and no other's
//   - a live view changes the layout there and back: the strips are what they were
//   - what works on a block in the strips works here, by real window events: click, double click, knob, cable, drag, menus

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
#include "pq/document/commands.h"
#include "pq/document/meta.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/main_path.h"
#include "pq/meta/wavetable.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/fake_transport.h"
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

// The circuit window over the project `fill` makes, as islands.
struct Ui {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1600, 900};
  std::unique_ptr<Shell> shell;

  explicit Ui(const std::function<Status(doc::DocumentStore&)>& fill, bool islands = true) {
    ctx.setDeviceLibrary(&library());
    const Status s = fill(ctx.store());
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    auto sh = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(sh.ok(), (sh.ok() ? "" : sh.error().message));
    shell = std::move(*sh);
    d.tree().layoutNow();
    REQUIRE(d.enableGpu().ok());  // (a face lays its controls out when it paints)
    view().setPushAnimated(false);
    view().setAllTracks(true);
    if (islands) view().setCircuitLayout(doc::CircuitLayout::Islands);
    view().setShown(true, false);
    d.tree().layoutNow();
    d.step();
  }
  ~Ui() { d.tree().setRoot(std::make_unique<Widget>()); }

  ProjectPatchView& view() const {
    ProjectPatchView* v = findProjectPatch(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  const ProjectPatch& pp() const { return view().patch(); }
  const Node& node(doc::DeviceId id) const {
    const uint32_t n = pp().nodeOf(id);
    REQUIRE(n != kNone);
    return pp().nodes[n];
  }
  Vec2 dev(graph::Point2 w) const { return view().canvas().toDevice(w); }
  void around(graph::Point2 w, double zoom) {  // world point w in the middle
    const IRect r = view().canvas().rect();
    const double px = zoom * static_cast<double>(d.tree().scale());
    circuit::CircuitCanvas::View v;
    v.zoom = zoom, v.x = w.x - 0.5 * r.w / px, v.y = w.y - 0.5 * r.h / px;
    view().canvas().setView(v);
    d.tree().layoutNow();
    d.step();
  }
  Menu* menu() const {
    for (size_t i = shell->overlay().childCount(); i-- > 0;)
      if (auto* m = dynamic_cast<Menu*>(&shell->overlay().child(i))) return m;
    return nullptr;
  }
  // A point on control `param` of block `id`.
  std::optional<Vec2> control(doc::DeviceId id, std::string_view param) const {
    const Node& n = node(id);
    for (float y = 0.0f; y < n.h; y += 2.0f)
      for (float x = 0.0f; x < n.w; x += 2.0f)
        if (const Vec2 p = dev({n.x + x, n.y + y}); view().controlAt(p).device == id && view().controlAt(p).name == param && !view().canvas().pinAt(p).valid()) return Vec2{p.x + 2.0f, p.y + 2.0f};
    return std::nullopt;
  }
  bool selected(doc::DeviceId id) const {
    const std::vector<doc::DeviceId> s = view().selectedDevices();
    return std::find(s.begin(), s.end(), id) != s.end();
  }
};

LaneRect rectOf(const Node& n) { return n.group && n.groupOpen ? LaneRect{n.frameX0, n.frameY0, n.frameX1, n.frameY1} : LaneRect{n.x, n.y, n.x + n.w, n.y + n.h}; }

// The region around region `r`: the opened group or track it is in; the master for a track in no group; kNone for the master.
uint32_t around(const ProjectPatch& pp, uint32_t r) {
  const Region& g = pp.regions[r];
  if (g.parent != kNone) return g.parent;
  return r == pp.master ? kNone : pp.master;
}

bool same(const std::vector<LaneRect>& a, const std::vector<LaneRect>& b) {
  return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const LaneRect& p, const LaneRect& q) { return p.x0 == q.x0 && p.y0 == q.y0 && p.x1 == q.x1 && p.y1 == q.y1; });
}

// The signal reads from left to right in every track: only a cable that closes a loop runs back.
std::string backwards(const ProjectPatch& pp) {
  std::vector<std::vector<uint32_t>> to(pp.nodes.size());
  const auto top = [&](uint32_t n) { return pp.nodes[n].kind == NodeKind::Device && pp.nodes[n].capsule == kNone && !pp.nodes[n].folded; };
  std::vector<const Edge*> all;
  for (const Edge& e : pp.edges)
    if (e.cable && top(e.from) && top(e.to) && e.from != e.to && pp.nodes[e.from].band == pp.nodes[e.to].band && e.toPort < pp.nodes[e.to].inputs.size() &&
        !pp.nodes[e.to].inputs[e.toPort].param && !pp.nodes[e.to].inputs[e.toPort].anchored)
      to[e.from].push_back(e.to), all.push_back(&e);
  for (const Edge* e : all) {
    if (pp.nodes[e->from].x + pp.nodes[e->from].w <= pp.nodes[e->to].x) continue;
    std::vector<uint32_t> seen{e->to};
    for (size_t i = 0; i < seen.size(); ++i)
      for (const uint32_t n : to[seen[i]])
        if (std::find(seen.begin(), seen.end(), n) == seen.end()) seen.push_back(n);
    if (std::find(seen.begin(), seen.end(), e->from) == seen.end()) return "'" + pp.nodes[e->from].title + "' to '" + pp.nodes[e->to].title + "' runs back";
  }
  return "";
}

// A track's and a device group's name stands on its own top edge, a group track's and the master's in it.
std::string misplacedName(const ProjectPatch& pp) {
  for (const Island& is : pp.islands) {
    if (is.nameSize <= 0.0f) continue;
    const float x = is.nameX + 0.3f * is.nameSize * static_cast<float>(is.name.size()), off = 0.75f * is.nameSize;
    const bool inside = is.look == Island::Look::Group || is.look == Island::Look::Master;
    if (!is.outline.contains({x, is.nameY + off}) || is.outline.contains({x, is.nameY - off}) != inside)
      return "the name of " + is.name + " (look " + std::to_string(static_cast<int>(is.look)) + ") at " + std::to_string(is.nameX) + ", " + std::to_string(is.nameY) + ", size " + std::to_string(is.nameSize) + ", the island from " +
             std::to_string(is.outline.bounds.x0) + ", " + std::to_string(is.outline.bounds.y0) + " to " + std::to_string(is.outline.bounds.x1) + ", " + std::to_string(is.outline.bounds.y1);
  }
  return "";
}

// An opened group's sockets are on its island's line.
std::string looseSocket(const ProjectPatch& pp) {
  for (uint32_t r = 0; r < pp.regions.size(); ++r) {
    if (pp.regions[r].node == kNone) continue;
    const Node& g = pp.nodes[pp.regions[r].node];
    const std::span<const graph::Point2> line = pp.islands[r].outline.line();
    const auto off = [&](graph::Point2 p) {
      float least = 1e30f;
      for (size_t i = 0; i + 1 < line.size(); ++i) {
        const graph::Point2 a = line[i], b = line[i + 1];
        const float dx = b.x - a.x, dy = b.y - a.y, len = dx * dx + dy * dy;
        const float t = len > 0.0f ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / len, 0.0f, 1.0f) : 0.0f;
        least = std::min(least, std::hypot(a.x + t * dx - p.x, a.y + t * dy - p.y));
      }
      return least;
    };
    for (const Port& p : g.inputs)
      if (p.y >= 0.0f && off({g.x + p.x, g.y + p.y}) > 1.0f) return "input " + p.name + " of " + g.title + " is off its line";
    for (const Port& p : g.outputs)
      if (p.y >= 0.0f && off({g.x + g.w + p.x, g.y + p.y}) > 1.0f) return "output " + p.name + " of " + g.title + " is off its line";
  }
  return "";
}

// Everything the islands of a model have to be, "" when they are.
bool inLine(std::span<const graph::Point2> l, graph::Point2 p) {
  bool in = false;
  for (size_t i = 0; i + 1 < l.size(); ++i)
    if ((l[i].y > p.y) != (l[i + 1].y > p.y) && p.x < l[i].x + (l[i + 1].x - l[i].x) * ((p.y - l[i].y) / (l[i + 1].y - l[i].y))) in = !in;
  return in;
}

std::string wrong(const ProjectPatch& pp) {
  if (pp.islands.size() != pp.regions.size()) return "not one island for each region";
  const auto name = [&](uint32_t r) { return pp.islands[r].name + " (" + std::to_string(r) + ")"; };
  for (uint32_t r = 0; r < pp.regions.size(); ++r) {
    const IslandOutline& o = pp.islands[r].outline;
    if (o.empty()) return name(r) + " has no outline";
    const uint32_t a = around(pp, r);
    if (a == kNone) continue;
    for (uint32_t i = 0; i < o.lines; ++i)
      for (const graph::Point2 p : o.line(i))
        if (!pp.islands[a].outline.contains(p)) return name(r) + " leaves " + name(a) + " with line " + std::to_string(i);
    for (uint32_t s = 0; s < r; ++s) {
      if (around(pp, s) != a) continue;
      const IslandOutline& q = pp.islands[s].outline;
      // Their outermost lines keep clear of each other: each within the room the arranger leaves round its island.
      const std::span<const graph::Point2> far = o.line(o.lines - 1), other = q.line(q.lines - 1);
      for (const graph::Point2 p : far)
        if (inLine(other, p)) return "the outermost line of " + name(r) + " runs into that of " + name(s);
      for (const graph::Point2 p : other)
        if (inLine(far, p)) return "the outermost line of " + name(s) + " runs into that of " + name(r);
      if (o.bounds.x1 <= q.bounds.x0 || q.bounds.x1 <= o.bounds.x0 || o.bounds.y1 <= q.bounds.y0 || q.bounds.y1 <= o.bounds.y0) continue;
      for (const graph::Point2 p : o.line())
        if (q.contains(p)) return name(r) + " lies in " + name(s);
      for (const graph::Point2 p : q.line())
        if (o.contains(p)) return name(s) + " lies in " + name(r);
    }
  }
  for (uint32_t i = 0; i < pp.nodes.size(); ++i) {
    const Node& n = pp.nodes[i];
    if (n.folded || n.kind == NodeKind::Strip || n.kind == NodeKind::Output || n.kind == NodeKind::Terminal || (n.group && n.groupOpen)) continue;
    uint32_t in = n.band;
    if (n.capsule != kNone)
      for (uint32_t r = 0; r < pp.regions.size(); ++r)
        if (pp.regions[r].node == n.capsule) in = r;
    const LaneRect q = rectOf(n);
    for (const graph::Point2 p : {graph::Point2{q.x0, q.y0}, {q.x1, q.y0}, {q.x0, q.y1}, {q.x1, q.y1}})
      if (!pp.islands[in].outline.contains(p)) return "block '" + n.title + "' (" + std::to_string(i) + ") is not in " + name(in);
    for (uint32_t r = 0; r < pp.regions.size(); ++r) {  // … and in no other than those around that one
      bool holds = false;
      for (uint32_t a = in; a != kNone && !holds; a = around(pp, a)) holds = a == r;
      if (!holds && pp.islands[r].outline.contains({0.5f * (q.x0 + q.x1), 0.5f * (q.y0 + q.y1)}))
        return "block '" + n.title + "' (" + std::to_string(i) + ") is in " + name(r) + " too";
    }
    for (uint32_t j = 0; j < i; ++j) {
      const Node& m = pp.nodes[j];
      if (m.folded || m.kind == NodeKind::Strip || m.kind == NodeKind::Terminal || (m.group && m.groupOpen)) continue;
      const LaneRect t = rectOf(m);
      if (q.x0 < t.x1 - 0.5f && t.x0 < q.x1 - 0.5f && q.y0 < t.y1 - 0.5f && t.y0 < q.y1 - 0.5f) return "blocks '" + n.title + "' and '" + m.title + "' overlap";
    }
  }
  if (const std::string w = backwards(pp); !w.empty()) return w;
  if (const std::string w = looseSocket(pp); !w.empty()) return w;  // (the sockets' inner sides are the Terminals)
  return misplacedName(pp);
}

struct Fixture {
  const char* name;
  std::function<Status(doc::DocumentStore&)> fill;
};
const std::vector<Fixture>& fixtures() {
  static const std::vector<Fixture> all = {
      {"sketch", [](doc::DocumentStore& s) { return buildSketchProject(s); }},
      {"wide", [](doc::DocumentStore& s) { return buildWideProject(s, 24); }},
      {"faces", [](doc::DocumentStore& s) { return buildMetaFacesProject(s); }},
      {"wavetable", [](doc::DocumentStore& s) { return buildMetaWavetableProject(s); }},
      {"chain", [](doc::DocumentStore& s) { return buildMetaChainProject(s); }},
      {"envelope", [](doc::DocumentStore& s) { return buildMetaEnvelopeProject(s); }},
      {"vca", [](doc::DocumentStore& s) { return buildMetaVcaProject(s); }},
      {"spectrum", [](doc::DocumentStore& s) { return buildSpectrumProject(s); }},
      {"groups", [](doc::DocumentStore& s) { return buildGroupProject(s); }},
      {"nested groups", [](doc::DocumentStore& s) { return buildNestedGroupProject(s); }},
      {"free rack", [](doc::DocumentStore& s) { return buildFreeRackProject(s); }},
      {"panels", [](doc::DocumentStore& s) { return buildPanelProject(s); }},
  };
  return all;
}

// "Keys": the default instrument → gain → tanh → gain; "Bass": the default instrument.
struct Song {
  doc::TrackId keys, bass;
  doc::DeviceId synth, a, b, c;
  Status fill(doc::DocumentStore& st) {
    const auto run = [&](const doc::ops::EditResult& e) {
      REQUIRE_MESSAGE(e.ok(), (e.ok() ? "" : e.error().message));
      REQUIRE(st.dispatch(e->command).ok());
      return e;
    };
    keys = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "Keys"))->tracks.at(0);
    bass = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, keys, "Bass"))->tracks.at(0);
    synth = doc::mainPath(*st.current(), *doc::findTrackPtr(*st.current(), keys)).blocks.at(0)->id;
    a = run(doc::ops::addDevice(*st.current(), st.ids(), keys, "atom:gain", doc::DeviceKind::AudioEffect))->devices.at(0);
    b = run(doc::ops::addDevice(*st.current(), st.ids(), keys, "atom:tanh", doc::DeviceKind::AudioEffect))->devices.at(0);
    c = run(doc::ops::addDevice(*st.current(), st.ids(), keys, "atom:gain", doc::DeviceKind::AudioEffect))->devices.at(0);
    return Ok{};
  }
};

}  // namespace

TEST_CASE("islands (IS.4): every fixture project: the lowered graph's model, each island inside the one around it and clear of those beside it") {
  for (const Fixture& f : fixtures()) {
    INFO(f.name);
    Ui u(f.fill);
    REQUIRE(u.pp().layout == doc::CircuitLayout::Islands);
    CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
    CHECK(wrong(u.pp()) == "");
    for (const Band& b : u.pp().bands) {
      CHECK(b.laneH == 0.0f);
      REQUIRE(b.source != kNone);  // a track's notes or clips; what is summed in a group, a return, the master
      const bool plays = b.kind == doc::TrackKind::Midi || b.kind == doc::TrackKind::Audio;
      CHECK(u.pp().nodes[b.source].kind == (plays ? NodeKind::Track : NodeKind::Sum));
    }
  }
}

TEST_CASE("islands (IS.4): many tracks: about as wide and high as the window") {
  for (const int tracks : {12, 40}) {
    INFO(tracks);
    Ui u([tracks](doc::DocumentStore& s) { return buildWideProject(s, static_cast<uint32_t>(tracks)); });
    const IslandRect& all = u.pp().islands[u.pp().master].outline.outerBounds;
    const IRect r = u.view().canvas().rect();
    const float shape = (all.x1 - all.x0) / (all.y1 - all.y0) * static_cast<float>(r.h) / static_cast<float>(r.w);
    CHECK(shape > 0.5f);
    CHECK(shape < 2.0f);
  }
}

TEST_CASE("islands (IS.4): a long name keeps to its island's top edge: the row makes room, then it is cut") {
  Ui u([](doc::DocumentStore& s) { return buildMetaChainProject(s); });
  const uint32_t b = [&] {
    for (uint32_t i = 0; i < u.pp().bands.size(); ++i)
      if (u.pp().bands[i].name == "Meta Bass") return i;
    return kNone;
  }();
  REQUIRE(b != kNone);
  const doc::TrackId bass = u.pp().bands[b].track;
  const auto named = [&](const std::string& name) {
    REQUIRE(u.ctx.store().dispatch(doc::RenameTrack{bass, name}).ok());
    u.d.step();
    return u.pp().islands[b].name;
  };
  // In its island from end to end (0.62 of its size a letter, as the builder counts).
  const auto fits = [&] {
    const Island& is = u.pp().islands[b];
    float letters = 0.0f;
    for (const char c : is.name) letters += (static_cast<uint8_t>(c) & 0xC0) != 0x80 ? 1.0f : 0.0f;
    return is.nameX > is.outline.bounds.x0 && is.nameX + 0.62f * is.nameSize * letters < is.outline.bounds.x1;
  };
  CHECK(named("B") == "B");
  const float apart = u.pp().bands[b].x1 - u.pp().bands[b].x0;
  CHECK(named("Bass, doubled") == "Bass, doubled");
  CHECK(u.pp().bands[b].x1 - u.pp().bands[b].x0 > apart);
  CHECK(fits());
  CHECK(wrong(u.pp()) == "");
  const std::string longest = "Bass, doubled an octave up with the one of the 2nd take, \xC3\xA4\xC3\xB6\xC3\xBC\xC3\xA4\xC3\xB6\xC3\xBC\xC3\xA4\xC3\xB6\xC3\xBC and all that was under it before the mix of last week";
  const std::string cut = named(longest);
  CHECK(cut.size() < longest.size());
  CHECK(cut.ends_with("\xE2\x80\xA6"));
  CHECK(longest.starts_with(cut.substr(0, cut.size() - 3)));
  CHECK(fits());
  CHECK(wrong(u.pp()) == "");
}

TEST_CASE("islands (IS.4): a live view changes its layout there and back: the strips are what they were") {
  Ui u([](doc::DocumentStore& s) { return buildNestedGroupProject(s); }, false);
  const auto places = [&] {
    std::vector<LaneRect> out;
    for (const Node& n : u.pp().nodes) out.push_back({n.x, n.y, n.w, n.h});
    for (const Band& b : u.pp().bands) out.push_back({b.x0, b.y, b.x1, b.h});
    return out;
  };
  const std::vector<LaneRect> strips = places();
  CHECK(u.pp().islands.empty());
  std::vector<LaneRect> islands;
  for (int i = 0; i < 3; ++i) {
    u.view().setCircuitLayout(doc::CircuitLayout::Islands);
    u.d.step();
    CHECK(u.pp().islands.size() == u.pp().regions.size());
    CHECK(wrong(u.pp()) == "");
    if (i == 0) islands = places();
    CHECK(same(places(), islands));
    u.view().setCircuitLayout(std::nullopt);
    u.d.step();
    CHECK(u.pp().islands.empty());
    CHECK(same(places(), strips));
  }
}

TEST_CASE("islands (IS.4): a view at rest asks for no frame") {
  Ui u([](doc::DocumentStore& s) { return buildSketchProject(s); });
  for (int i = 0; i < 40 && u.d.tree().needsFrame(); ++i) u.d.step();
  CHECK_FALSE(u.d.tree().needsFrame());
}

TEST_CASE("islands (IS.4): a knob turned by window events: its parameter, one undo step") {
  Ui u([](doc::DocumentStore& s) { return buildMetaWavetableProject(s); });
  doc::DeviceId wave;
  doc::forEachTrack(*u.ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
    if (t.name == "Wave") wave = t.devices.at(0)->id;
  });
  const Node& n = u.node(wave);
  u.around({n.x + 0.5f * n.w, n.y + 0.5f * n.h}, 1.0);
  const meta::Type& type = meta::wavetableType();
  const auto value = [&] { return doc::metaParamValue(*doc::findDevice(*u.ctx.doc(), wave).device, "", type, static_cast<size_t>(type.paramIndex("drive"))); };
  const double before = value();
  const size_t steps = u.ctx.store().history().cursor();
  const std::optional<Vec2> knob = u.control(wave, "drive");
  REQUIRE(knob.has_value());
  u.d.drag(*knob, {knob->x, knob->y - 40.0f}, 8);
  u.d.step();
  CHECK(value() > before);
  CHECK(u.ctx.store().history().cursor() == steps + 1);
}

TEST_CASE("islands (IS.4): click, cable, drag and menus by window events") {
  Song s;
  Ui u([&](doc::DocumentStore& st) { return s.fill(st); });
  const Node& a = u.node(s.a);
  u.around({a.x + 0.5f * a.w, a.y + 0.5f * a.h}, 1.0);
  SUBCASE("a click selects the block, one on empty water lets go") {
    const Node& b = u.node(s.b);
    u.d.click(u.dev({b.x + 0.5f * b.w, b.y + 4.0f}));
    CHECK(u.selected(s.b));
    const Island& is = u.pp().islands[u.pp().bandOf(s.keys)];
    // Inside the island, under all blocks of it.
    u.d.click(u.dev({b.x + 0.5f * b.w, is.outline.bounds.y1 - 6.0f}));
    CHECK_FALSE(u.selected(s.b));
  }
  SUBCASE("a click on its name selects the track") {
    const Island& is = u.pp().islands[u.pp().bandOf(s.bass)];
    const graph::Point2 name{is.nameX + 0.8f * is.nameSize, is.nameY};
    u.around(name, 0.5);
    u.d.click(u.dev(name));
    CHECK(u.ctx.selectedTrack() == s.bass);
  }
  SUBCASE("a cable drawn from an output to an input") {
    const auto wires = [&] {
      const uint32_t a = u.pp().nodeOf(s.a), c = u.pp().nodeOf(s.c);
      return std::count_if(u.pp().edges.begin(), u.pp().edges.end(), [&](const Edge& e) { return e.from == a && e.to == c; });
    };
    const auto had = wires();
    const uint32_t from = u.pp().nodeOf(s.a), to = u.pp().nodeOf(s.c);
    u.around(u.view().canvas().portWorld(from, 0, false), 0.6);
    u.d.drag(u.dev(u.view().canvas().portWorld(from, 0, false)), u.dev(u.view().canvas().portWorld(to, 0, true)), 12);
    u.d.step();
    CHECK(wires() == had + 1);
    CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
    CHECK(wrong(u.pp()) == "");
  }
  SUBCASE("a cable back to a block before it: the row stays in order, the island goes round the loop") {
    const uint32_t from = u.pp().nodeOf(s.c), to = u.pp().nodeOf(s.a);
    u.around(u.view().canvas().portWorld(to, 0, true), 0.6);
    u.d.drag(u.dev(u.view().canvas().portWorld(from, 0, false)), u.dev(u.view().canvas().portWorld(to, 0, true)), 12);
    u.d.step();
    const uint32_t first = u.pp().nodeOf(s.a), last = u.pp().nodeOf(s.c);
    const auto e = std::find_if(u.pp().edges.begin(), u.pp().edges.end(), [&](const Edge& x) { return x.from == last && x.to == first; });
    REQUIRE(e != u.pp().edges.end());
    CHECK(u.pp().nodes[first].x < u.pp().nodes[u.pp().nodeOf(s.b)].x);
    CHECK(u.pp().nodes[u.pp().nodeOf(s.b)].x < u.pp().nodes[last].x);
    for (const graph::Point2 p : e->points) CHECK(u.pp().islands[u.pp().bandOf(s.keys)].outline.contains(p));
    CHECK(wrong(u.pp()) == "");
  }
  SUBCASE("a block moved by hand goes back to its place (IS.7 keeps it); the strips do not move") {
    const auto strips = [&] {
      const circuit::CircuitCanvas::View at = u.view().canvas().view();
      u.view().setCircuitLayout(std::nullopt);
      u.d.step();
      std::vector<LaneRect> all;
      for (const Node& n : u.pp().nodes) all.push_back({n.x, n.y, n.w, n.h});
      u.view().setCircuitLayout(doc::CircuitLayout::Islands);
      u.view().canvas().setView(at);
      u.d.step();
      return all;
    };
    const std::vector<LaneRect> before = strips();
    const Node was = u.node(s.b);
    const size_t steps = u.ctx.store().history().cursor();
    const Vec2 at = u.dev({was.x + 0.5f * was.w, was.y + 3.0f});
    u.d.drag(at, {at.x + 30.0f, at.y + 220.0f}, 8, mod::kCtrl);
    u.d.step();
    CHECK(u.node(s.b).x == was.x);
    CHECK(u.node(s.b).y == was.y);
    // (The places inside the device groups are stored with any move, the same for every layout: saved_places.h.)
    for (const auto& [id, n] : u.ctx.store().view().patchNudges) CHECK((n.placeIn != 0 || (n.dx == 0.0f && n.dy == 0.0f && !n.mixerPlaced)));
    CHECK(u.ctx.store().history().cursor() == steps);
    CHECK(wrong(u.pp()) == "");
    CHECK(same(strips(), before));
  }
  SUBCASE("a mixer dragged goes back too") {
    const Node was = u.pp().nodes[u.pp().bands[u.pp().bandOf(s.keys)].mixer];
    u.around({was.x + 0.5f * was.w, was.y + 0.5f * was.h}, 0.7);
    const Vec2 at = u.dev({was.x + 0.5f * was.w, was.y + 3.0f});
    u.d.drag(at, {at.x + 60.0f, at.y + 40.0f}, 8);
    u.d.step();
    const Node& now = u.pp().nodes[u.pp().bands[u.pp().bandOf(s.keys)].mixer];
    CHECK(now.x == was.x);
    CHECK(now.y == was.y);
  }
  SUBCASE("two blocks grouped and the group closed, opened, dissolved") {
    const std::vector<doc::DeviceId> two{s.a, s.b};
    REQUIRE(u.view().groupDevices(two));
    u.d.step();
    const doc::DeviceId g = doc::findDevice(*u.ctx.doc(), s.a).device->group;
    REQUIRE(g.valid());
    for (const bool open : {true, false, true}) {
      u.view().setGroupOpen(g, open);
      u.d.step();
      CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
      CHECK(wrong(u.pp()) == "");
    }
    while (u.ctx.store().history().cursor() > 0 && doc::findDevice(*u.ctx.doc(), g).device != nullptr) REQUIRE(u.ctx.store().undo());
    u.d.step();
    CHECK(wrong(u.pp()) == "");
  }
  SUBCASE("the menus open on a block, on a track's ground and on the water around") {
    const auto menuAt = [&](Vec2 p) {
      u.d.click(p, mod::kNone, PointerButton::Right);
      u.d.step();
      const bool open = u.menu() != nullptr;
      u.d.press("Escape");
      u.d.step();
      return open;
    };
    const Node& b = u.node(s.b);
    CHECK(menuAt(u.dev({b.x + 0.5f * b.w, b.y + 4.0f})));
    const Island& is = u.pp().islands[u.pp().bandOf(s.keys)];
    CHECK(menuAt(u.dev({b.x + 0.5f * b.w, is.outline.bounds.y1 - 6.0f})));
  }
}
