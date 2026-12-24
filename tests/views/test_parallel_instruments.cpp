// BR22.C (ticket 2026-12-21_23-00-23): two instruments in parallel in one track's circuit, built by hand through the real
// window dispatch: modules on the canvas, cables from the notes jack and into the mixer's jack, Ctrl+G, Ctrl+Shift+G, undo.
// A group whose content reads the notes is an instrument, however it was made.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/instrument_groups.h"
#include "pq/document/lower.h"
#include "pq/document/main_path.h"
#include "pq/ui/test_driver.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/fake_transport.h"
#include "pq/views/project_patch/circuit_window.h"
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

// "Keys" with the default instrument on its path, and three modules off it, right of it: an oscillator's phase, a
// wavetable, an envelope. Nothing is wired to them.
struct Ui {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1600, 900};
  std::unique_ptr<Shell> shell;
  doc::TrackId keys, other;
  doc::DeviceId synth, pa, wt, env;

  doc::ops::EditResult run(const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? "" : e.error().message));
    REQUIRE(ctx.store().dispatch(e->command).ok());
    return e;
  }
  doc::DeviceId module(const char* name) {
    return run(doc::ops::addDevice(*ctx.doc(), ctx.store().ids(), keys, std::string("module:") + name, doc::DeviceKind::AudioEffect,
                                   doc::ops::kOffPath))->devices.at(0);
  }
  Ui() {
    ctx.setDeviceLibrary(&library());
    doc::DocumentStore& st = ctx.store();
    keys = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "Keys"))->tracks.at(0);
    other = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, keys, "Other"))->tracks.at(0);
    synth = doc::mainPath(*st.current(), *doc::findTrackPtr(*st.current(), keys)).blocks.at(0)->id;
    pa = module("phase_acc"), wt = module("wavetable"), env = module("envelope");
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    d.tree().layoutNow();
    view().setPushAnimated(false);
    view().setShown(true, false);
    d.tree().layoutNow();
    view().focusBand(keys, false);
    fit();
    // In a row right of the synth, with room between.
    const Node s0 = node(synth);  // (a copy: every nudge rebuilds the model)
    float x = s0.x + s0.w + 160.0f;
    for (const doc::DeviceId i : {pa, wt, env}) {
      view().nudge(i.value, x - node(i).x, s0.y + 60.0f - node(i).y);
      x += node(i).w + 60.0f;
    }
    fit();
  }
  ~Ui() { d.tree().setRoot(std::make_unique<Widget>()); }

  ProjectPatchView& view() const {
    ProjectPatchView* v = findProjectPatch(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  const ProjectPatch& pp() const { return view().patch(); }
  size_t history() const { return ctx.store().history().cursor(); }
  const Band& band() const { return pp().bands[pp().bandOf(keys)]; }
  uint32_t at(doc::DeviceId id) const {
    const uint32_t n = pp().nodeOf(id);
    REQUIRE(n != kNone);
    return n;
  }
  const Node& node(doc::DeviceId id) const { return pp().nodes[at(id)]; }
  Vec2 dev(graph::Point2 w) const { return view().canvas().toDevice(w); }
  void fit() {
    settle();
    view().sync();
    const Band& b = band();
    const IRect r = view().canvas().rect();
    circuit::CircuitCanvas::View v;
    const double wide = static_cast<double>(b.x1 + 420.0f - (b.x0 - 60.0f)), high = static_cast<double>(b.h + 80.0f);
    constexpr double kRulerPx = 60.0;  // the ruler lies over the canvas's top
    v.zoom = std::min({1.0, static_cast<double>(r.w) / wide, (static_cast<double>(r.h) - kRulerPx) / high});
    v.x = b.x0 - 60.0f, v.y = b.y - kRulerPx / v.zoom;
    view().canvas().setView(v);
    d.tree().layoutNow();
    d.step();
    d.tree().setFocus(&view().canvas());
  }
  Vec2 pin(uint32_t n, uint32_t k, bool input) const { return dev(view().canvas().portWorld(n, k, input)); }
  Vec2 in(doc::DeviceId id) const {
    REQUIRE(node(id).mainIn >= 0);
    return pin(at(id), static_cast<uint32_t>(node(id).mainIn), true);
  }
  Vec2 out(doc::DeviceId id) const { return pin(at(id), 0, false); }
  Vec2 notes() const { return pin(band().source, 0, false); }
  Vec2 mixerJack() const { return pin(band().mixer, 0, true); }
  void cable(Vec2 from, Vec2 to) {
    REQUIRE(view().canvas().rect().contains(from));
    REQUIRE(view().canvas().rect().contains(to));
    const size_t h0 = history();
    d.drag(from, to, 8);
    d.step();
    REQUIRE_MESSAGE(history() == h0 + 1, ctx.status());
    settle();
  }
  void chain() {  // notes → pa → wt → env → mixer
    fit(), cable(notes(), in(pa));
    fit(), cable(out(pa), in(wt));
    fit(), cable(out(wt), in(env));
    fit(), cable(out(env), mixerJack());
  }
  void select(std::vector<doc::DeviceId> ids) {
    std::vector<uint32_t> sn;
    for (const doc::DeviceId i : ids) sn.push_back(view().scene().sceneNode[at(i)]);
    std::sort(sn.begin(), sn.end());
    view().canvas().select(sn, {});
    d.tree().setFocus(&view().canvas());
  }
  void floating() {  // the circuit in its own window (the app's default here), the whole project in it (CV.2)
    view().setAllTracks(true);
    view().setShown(false, false);
    ViewPrefs p = ctx.viewPrefs();
    p.circuitMode = CircuitMode::Floating;
    ctx.setViewPrefs(p);
    d.step();
    press("Ctrl+W");
    REQUIRE(circuitWindows(*shell)->window() != nullptr);
    fit();
  }
  void clickTitle(doc::DeviceId id) {  // an open group's title strip, near enough to be hit (far out its edge resizes)
    const Node& n = node(id);
    REQUIRE(n.groupOpen);
    circuit::CircuitCanvas::View v;
    v.zoom = 1.0, v.x = n.x - 40.0f, v.y = n.y - 40.0f;
    view().canvas().setView(v);
    d.tree().layoutNow();
    d.step();
    d.click(dev({n.x + 200.0f, n.y + metrics::kCapsuleTitle * 0.5f}));
    d.step();
    REQUIRE(view().selectedDevices() == std::vector<doc::DeviceId>{id});
    d.tree().setFocus(&view().canvas());
  }
  void press(const char* k) {
    CHECK(d.press(k) != KeyResult::Unhandled);
    settle();
  }
  void settle() {  // until no push glides
    d.step();
    d.tree().layoutNow();
    for (int i = 0; i < 60; ++i) d.step();
    view().landPush();
    d.tree().layoutNow();
    d.step();
  }
  doc::DeviceId groupOf(doc::DeviceId id) const { return doc::findDevice(*ctx.doc(), id).device->group; }
  bool instrument(doc::DeviceId g) const { return doc::isInstrumentGroup(*ctx.doc(), g); }
  const doc::Wire* wire(auto&& pick) const {
    for (const doc::Wire& w : doc::wiresOf(*ctx.doc()))
      if (pick(w)) return &w;
    return nullptr;
  }
  bool lowered(const doc::Wire* w) const {
    REQUIRE(w != nullptr);
    view().sync();
    for (const doc::WireState& s : view().lowered()->wires)
      if (s.id == w->id) return s.status == doc::WireStatus::Lowered;
    return false;
  }
  std::vector<graph::Point2> places() const {
    std::vector<graph::Point2> p;
    for (const doc::DeviceId i : {synth, pa, wt, env}) p.push_back({node(i).x, node(i).y});
    return p;
  }
};

void same(const std::vector<graph::Point2>& p, const std::vector<graph::Point2>& q) {
  REQUIRE(p.size() == q.size());
  for (size_t i = 0; i < p.size(); ++i) {
    CAPTURE(i);
    CHECK(std::fabs(p[i].x - q[i].x) < 0.6f);
    CHECK(std::fabs(p[i].y - q[i].y) < 0.6f);
  }
}

}  // namespace

TEST_CASE("parallel instruments (BR22.C): a cable dropped on the mixer's jack goes into the mixer") {
  Ui u;
  u.cable(u.out(u.env), u.mixerJack());
  CHECK(u.wire([&](const doc::Wire& w) { return w.from == u.env && w.toMixer() && w.mixer == u.keys; }) != nullptr);
}

TEST_CASE("parallel instruments (BR22.C): modules wired by hand, Ctrl+G — a second instrument, its cables through In and Out; "
          "Ctrl+Shift+G gives the cables and the places back; undo and redo all of it") {
  Ui u;
  bool glide = false;
  SUBCASE("blocks jump") {}
  SUBCASE("blocks glide apart (as in the app)") { glide = true; }
  SUBCASE("in the floating window, the track selected (the Device view shows it too)") {
    glide = true;
    u.floating();
    dynamic_cast<ArrangementView&>(*u.shell->slot(ShellSlot::TrackArea).find("arrangement")).selectTrack(u.keys, 0);
    u.fit();
  }
  u.view().setPushAnimated(glide);
  u.chain();
  u.settle();
  const doc::WireList loose = doc::wiresOf(*u.ctx.doc());
  u.fit();
  const std::vector<graph::Point2> spread = u.places();
  const float synthAt = u.node(u.synth).x;
  const size_t h0 = u.history();
  u.select({u.pa, u.wt, u.env});
  u.press("Ctrl+G");
  CHECK(u.history() == h0 + 1);
  const doc::DeviceId g = u.groupOf(u.pa);
  REQUIRE_MESSAGE(g.valid(), u.ctx.status());
  CHECK(u.instrument(g));
  CHECK_FALSE(u.instrument(u.pa));
  CHECK(u.instrument(u.synth));
  CHECK(u.node(g).instrument);  // its title: "Instrument · 16 voices"
  u.settle();
  CHECK(u.node(u.synth).x == doctest::Approx(synthAt).epsilon(0.001));  // (it moved 56 right, for good)
  CHECK(u.lowered(u.wire([&](const doc::Wire& w) { return w.fromNoteSource() && w.to == g && w.mainLink(); })));
  CHECK(u.lowered(u.wire([&](const doc::Wire& w) { return w.from == g && w.port == doc::kGroupInPort && w.to == u.pa; })));
  CHECK(u.lowered(u.wire([&](const doc::Wire& w) { return w.from == u.env && w.to == g && w.param == doc::kGroupOutPort; })));
  CHECK(u.lowered(u.wire([&](const doc::Wire& w) { return w.from == g && w.toMixer(); })));
  const doc::WireList grouped = doc::wiresOf(*u.ctx.doc());
  const std::vector<graph::Point2> packed = u.places();
  u.press("Ctrl+Z");
  CHECK(doc::wiresOf(*u.ctx.doc()) == loose);
  same(u.places(), spread);
  u.press("Ctrl+Y");
  CHECK(doc::wiresOf(*u.ctx.doc()) == grouped);
  same(u.places(), packed);
  // Ungrouped: the very cables, the blocks where the open group showed them.
  u.fit();
  u.clickTitle(g);
  u.press("Ctrl+Shift+G");
  REQUIRE_MESSAGE(!u.groupOf(u.pa).valid(), u.ctx.status());
  CHECK(doc::wiresOf(*u.ctx.doc()) == loose);
  same(u.places(), packed);
  u.press("Ctrl+Z");
  CHECK(doc::wiresOf(*u.ctx.doc()) == grouped);
  same(u.places(), packed);
  u.press("Ctrl+Z");
  same(u.places(), spread);
  u.press("Ctrl+Y");
  same(u.places(), packed);
}

TEST_CASE("parallel instruments (BR22.C): grouped first, the notes cable drawn straight to the oscillator inside — an instrument "
          "by what it holds; the frame and its blocks stay put while the cables are drawn") {
  Ui u;
  u.cable(u.out(u.pa), u.in(u.wt));
  u.cable(u.out(u.wt), u.in(u.env));
  u.select({u.pa, u.wt, u.env});
  u.press("Ctrl+G");
  const doc::DeviceId g = u.groupOf(u.pa);
  REQUIRE(g.valid());
  CHECK_FALSE(u.instrument(g));
  u.fit();
  const std::vector<graph::Point2> before = u.places();
  const Node frame = u.node(g);
  u.cable(u.notes(), u.in(u.pa));
  CHECK(u.instrument(g));
  CHECK_FALSE(u.instrument(u.pa));
  CHECK(u.node(g).instrument);
  CHECK(u.lowered(u.wire([&](const doc::Wire& w) { return w.fromNoteSource() && w.to == u.pa; })));
  u.cable(u.out(u.env), u.mixerJack());
  CHECK(u.lowered(u.wire([&](const doc::Wire& w) { return w.from == u.env && w.toMixer(); })));
  same(u.places(), before);
  CHECK(std::fabs(u.node(g).x - frame.x) < 0.6f);
  CHECK(std::fabs(u.node(g).w - frame.w) < 0.6f);
  // Cut again: a plain group, as before.
  u.press("Ctrl+Z");
  u.press("Ctrl+Z");
  CHECK_FALSE(u.instrument(g));
}

TEST_CASE("parallel instruments (BR22.C): the only instrument deleted, loose modules are the track's path — Ctrl+G makes them its "
          "instrument") {
  Ui u;
  u.chain();
  u.clickTitle(u.synth);
  u.press("Delete");
  REQUIRE(doc::findDevice(*u.ctx.doc(), u.synth).device == nullptr);
  CHECK(u.wire([&](const doc::Wire& w) { return w.fromNoteSource() && w.toMixer() && w.mixer == u.keys; }) == nullptr);  // (nothing useless left)
  u.fit();
  u.select({u.pa, u.wt, u.env});
  u.press("Ctrl+G");
  const doc::DeviceId g = u.groupOf(u.pa);
  REQUIRE_MESSAGE(g.valid(), u.ctx.status());
  CHECK(u.instrument(g));
  // It has no `voices` setting: it plays the 16 its title says (it played the link's 24).
  CHECK(doc::findDevice(*u.ctx.doc(), g).device->setting(doc::kGroupVoices) == nullptr);
  for (size_t i = 0; i < u.view().lowered()->trackIds.size(); ++i)
    if (u.view().lowered()->trackIds[i] == u.keys) CHECK(u.view().lowered()->graph.tracks[i].maxVoices == doc::kDefaultGroupVoices);
  u.press("Ctrl+Z");
  CHECK_FALSE(u.groupOf(u.pa).valid());
}

TEST_CASE("parallel instruments (BR22.C): a whole instrument is not swallowed by a group") {
  Ui u;
  u.chain();
  u.select({u.pa, u.wt, u.env});
  u.press("Ctrl+G");
  const doc::DeviceId g = u.groupOf(u.pa);
  const doc::DeviceId fx = u.module("saturator");
  u.fit();
  const size_t h0 = u.history();
  u.select({g, fx});
  (void)u.d.press("Ctrl+G");
  u.d.step();
  CHECK(u.history() == h0);
  CHECK(u.instrument(g));
}

TEST_CASE("parallel instruments (BR22.C): blocks selected in the floating circuit of a track that was not selected — the keys stay "
          "with the circuit (Ctrl+G groups them, not the track)") {
  Ui u;
  u.floating();
  auto* arr = dynamic_cast<ArrangementView*>(u.shell->slot(ShellSlot::TrackArea).find("arrangement"));
  REQUIRE(arr != nullptr);
  arr->selectTrack(u.other, 0);
  u.d.step();
  REQUIRE(u.ctx.selectedTrack() == u.other);
  u.fit();
  const Node& n = u.node(u.wt);
  u.d.click(u.dev({n.x + n.w * 0.5f, n.y + 3.0f}));
  u.d.step();
  REQUIRE(u.ctx.selectedTrack() == u.keys);
  CHECK(u.d.tree().focus() == &u.view().canvas());
  u.press("Ctrl+G");
  CHECK(u.groupOf(u.wt).valid());
}

TEST_CASE("parallel instruments (BR22.C): Delete on an instrument with an effect after it — the effect is not fed the notes (it played "
          "their Hz: a loud DC); a new instrument goes before it") {
  Ui u;
  const doc::DeviceId sat = u.run(doc::ops::addDevice(*u.ctx.doc(), u.ctx.store().ids(), u.keys, "module:saturator",
                                                      doc::DeviceKind::AudioEffect))->devices.at(0);
  auto path = [&] {
    std::vector<doc::DeviceId> v;
    for (const doc::Device* x : doc::mainPath(*u.ctx.doc(), *doc::findTrackPtr(*u.ctx.doc(), u.keys)).blocks) v.push_back(x->id);
    return v;
  };
  u.fit();
  REQUIRE(path() == std::vector<doc::DeviceId>{u.synth, sat});
  u.clickTitle(u.synth);
  u.press("Delete");
  REQUIRE(doc::findDevice(*u.ctx.doc(), u.synth).device == nullptr);
  CHECK(u.wire([&](const doc::Wire& w) { return w.fromNoteSource() && w.to == sat; }) == nullptr);
  CHECK(u.wire([&](const doc::Wire& w) { return w.from == sat && w.toMixer(); }) != nullptr);
  const doc::DeviceId next = u.run(doc::ops::addDevice(*u.ctx.doc(), u.ctx.store().ids(), u.keys, "module:operator",
                                                       doc::DeviceKind::Instrument, 0))->devices.at(0);
  CHECK(path() == std::vector<doc::DeviceId>{next, sat});
  CHECK(u.instrument(next));
}
