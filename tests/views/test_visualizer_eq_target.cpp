// VS.4b, the second review: whose EQ an edit lands on while what is shown changes under it.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "../../src/views/src/visualizer/eq_brush_tool.h"
#include "../../src/views/src/visualizer/eq_lines.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "../support/blocks.h"
#include "pq/document/commands.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/edit_modules.h"
#include "pq/document/paint_eq.h"
#include "pq/ui/overlay.h"
#include "visualizer_stage.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::visualizer;

namespace {

constexpr double kBeat = static_cast<double>(kPpq);

// Drums (Kick, Snare), Bass, Pad and a return. The port's list follows the document at once, as VisualizerService's does when
// it is asked; `changed` comes when the test says so.
struct Live : vtest::Stage {
  std::map<uint32_t, uint32_t> slots;
  ViewContext::Subscription sub;
  VisualizerWindow* w = nullptr;
  doc::TrackId drums, kick, snare, bass, pad;
  Live() : vtest::Stage(1100, 600) {
    drums = add("Drums", doc::TrackKind::Group), kick = add("Kick", doc::TrackKind::Audio, drums), snare = add("Snare", doc::TrackKind::Audio, drums);
    bass = add("Bass", doc::TrackKind::Audio), pad = add("Pad", doc::TrackKind::Audio), add("Echo", doc::TrackKind::Return);
    list();
    for (const VisualizerSource& s : port.list) vtest::print(port.store, s.source, 1, "Pad", 0.0, 16.0);
    sub = ctx.subscribe([this](const doc::StoreEvent&) { list(); });
    w = &open({0.0f, 0.0f, 1000.0f, 420.0f});
    w->print().setTimeView(0.0, w->print().plotRect().w / (16.0 * kBeat));
    d.advance(0.1);
  }
  doc::TrackId add(const std::string& name, doc::TrackKind kind, doc::TrackId parent = {}) {
    doc::Track t = doc::makeTrack(ctx.store().ids().track(), kind, name);
    const doc::TrackId id = t.id;
    REQUIRE(ctx.store().dispatch(doc::AddTrack{std::make_shared<const doc::Track>(std::move(t)), parent}).ok());
    return id;
  }
  void list() {
    port.list.clear();
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track* parent) {
      if (t.kind == doc::TrackKind::Master) return;
      const uint32_t slot = slots.try_emplace(t.id.value, static_cast<uint32_t>(slots.size())).first->second;
      VisualizerSource s;
      s.source = slot, s.track = t.id, s.name = t.name, s.rgb = 0x8499F0;
      if (parent != nullptr) s.parent = parent->id;
      s.group = t.kind == doc::TrackKind::Group, s.isReturn = t.kind == doc::TrackKind::Return, s.sounds = !s.isReturn;
      s.paint = std::make_shared<const PaintLog>(PaintLog{{1, {}}});
      port.list.push_back(std::move(s));
    });
  }
  Vec2 at(double hz) { return {vtest::centre(w->print().plotRect()).x, w->print().yOfRow(dsp::sourceRowOf(static_cast<float>(hz)))}; }
  void tool(const char* name) { d.click(vtest::centre(w->tools().find(name)->rect())); }
  void name(const std::string& n, bool open = false) {
    for (size_t i = 0; i < w->legend().items().size(); ++i)
      if (w->legend().items()[i].name == n) {
        const Vec2 p = vtest::centre(w->legend().itemRect(i));
        open ? d.doubleClick(p) : d.click(p);
        return;
      }
    FAIL("no name " << n);
  }
  std::string chip() { return w->tools().eq().visible() ? w->tools().eq().text().track + ": " + w->tools().eq().text().name : std::string(); }
  std::string nameOf(doc::TrackId t) const {
    if (ctx.doc()->master && ctx.doc()->master->id == t) return "Master";
    const doc::Track* at = doc::findTrackPtr(*ctx.doc(), t);
    return at != nullptr ? at->name : std::string("gone");
  }
  std::vector<doc::PaintEq> eqs(doc::TrackId t) const { return doc::paintEqs(*ctx.doc(), t); }
  doc::TrackId master() const { return ctx.doc()->master->id; }
};

// The tracks whose blocks or lanes differ. (One that was not there is none: no input makes a track, but a gesture that ends without an
// edit brings back what was deleted elsewhere since the press.)
std::vector<doc::TrackId> edited(const doc::Snapshot& a, const doc::Snapshot& b) {
  std::vector<doc::TrackId> out;
  if (a == b) return out;
  doc::forEachTrack(*b, [&](const doc::Track& t, const doc::Track*) {
    const doc::Track* was = doc::findTrackPtr(*a, t.id);
    if (was != nullptr && (was->devices != t.devices || was->lanes != t.lanes)) out.push_back(t.id);
  });
  return out;
}

}  // namespace

TEST_CASE("VS.4b target: an edit lands on the track the strip names, whatever happens to what is shown") {
  int edits = 0, on[4] = {};
  for (uint32_t seed = 1; seed <= 40; ++seed) {
    CAPTURE(seed);
    Live s;
    std::mt19937 rng(seed);
    const auto pick = [&](int n) { return static_cast<int>(rng() % static_cast<uint32_t>(n)); };
    const auto tracks = [&] {
      std::vector<doc::TrackId> out;
      doc::forEachTrack(*s.ctx.doc(), [&](const doc::Track& t, const doc::Track*) { if (t.kind != doc::TrackKind::Master) out.push_back(t.id); });
      return out;
    };
    int added = 0;
    // Something from elsewhere: the arrangement, an undo, the engine.
    const auto elsewhere = [&] {
      const std::vector<doc::TrackId> all = tracks();
      const doc::TrackId t = all[static_cast<size_t>(pick(static_cast<int>(all.size())))];
      const doc::Track* is = doc::findTrackPtr(*s.ctx.doc(), t);
      switch (pick(7)) {
        case 0:
        case 1: (void)s.ctx.store().dispatch(doc::SetTrackSolo{t, !is->mixer.solo}); break;
        case 2: (void)s.add("T" + std::to_string(++added), doc::TrackKind::Audio, pick(2) == 0 ? s.drums : doc::TrackId{}); break;
        case 3: if (all.size() > 3 && t != s.drums) (void)s.ctx.store().dispatch(doc::RemoveTrack{t}); break;
        case 4: (void)s.ctx.store().undo(); break;
        case 5: (void)s.ctx.store().redo(); break;
        default: if (s.port.changed) s.port.changed(); break;
      }
    };
    // What the user does in the picture: the strip says before whose EQ it is.
    const auto input = [&](auto&& f) {
      const std::string said = s.chip(), target = s.nameOf(s.w->target().track);
      const doc::Snapshot before = s.ctx.doc();
      f();
      for (const doc::TrackId t : edited(before, s.ctx.doc())) {
        CAPTURE(said);
        CHECK(target == s.nameOf(t));
        CHECK(said.starts_with(s.nameOf(t) + ": "));
        ++edits;
        ++on[t == s.master() ? 0 : t == s.drums ? 1 : t == s.kick || t == s.snare ? 2 : 3];
      }
    };
    for (int step = 0; step < 60; ++step) {
      CAPTURE(step);
      const Vec2 p = s.at(80.0 * std::exp2(0.1 * pick(70)));
      switch (pick(14)) {
        case 0: if (const auto& items = s.w->legend().items(); !items.empty()) s.d.click(vtest::centre(s.w->legend().itemRect(static_cast<size_t>(pick(static_cast<int>(items.size())))))); break;
        case 1: if (const auto& items = s.w->legend().items(); !items.empty()) s.d.doubleClick(vtest::centre(s.w->legend().itemRect(static_cast<size_t>(pick(static_cast<int>(items.size())))))); break;
        case 2:
        case 3: elsewhere(); break;
        case 4: s.d.press("Escape"); break;
        case 5: { const auto all = tracks(); s.w->drawOn(all[static_cast<size_t>(pick(static_cast<int>(all.size())))], {}); break; }
        case 6: input([&] { s.d.press("Delete"); }); break;
        case 7: input([&] { s.d.wheel(p, 1.0f); }); break;
        case 8:
        case 9: {  // VS.35: a filter from an edge of the picture, whatever is in hand
          const IRect r = s.w->print().plotRect();
          const Vec2 edge{p.x, pick(2) == 0 ? static_cast<float>(r.y) + 2.0f : static_cast<float>(r.bottom()) - 2.0f};
          input([&] { s.d.down(edge); });
          for (int k = pick(4); k > 0; --k) {
            if (pick(3) == 0) elsewhere();
            input([&] { s.d.move(k == 2 ? edge : Vec2{p.x, p.y + static_cast<float>(12 * k)}); });
          }
          if (pick(4) == 0) elsewhere();
          input([&] { s.d.up(pick(3) == 0 ? edge : p); });
          CHECK_FALSE(s.ctx.store().inGesture());
          CHECK_FALSE(s.w->lines().holding());
          break;
        }
        default:
          if (s.w->tools().mode() == PlotMode::Find) s.tool("eq-line");
          input([&] { s.d.down(p); });
          for (int k = pick(4); k > 0; --k) {
            if (pick(3) == 0) elsewhere();
            input([&] { s.d.move({p.x, p.y + static_cast<float>(12 * k)}); });
          }
          if (pick(4) == 0) elsewhere();
          input([&] { s.d.up({p.x, p.y + 12.0f}); });
          CHECK_FALSE(s.ctx.store().inGesture());
          break;
      }
      if (!visualizerOpen(*s.from)) break;  // (Esc, with nothing left to let go of)
      if (!s.w->tools().eq().visible()) continue;
      // (VS.35: also while another tool is in hand: the filters at the picture's edges are its.)
      const std::string tool = s.nameOf(s.w->lines().target().track), window = s.nameOf(s.w->target().track), strip = s.chip();
      CAPTURE(strip);
      CHECK(tool == window);
    }
  }
  MESSAGE(edits << " edits: master " << on[0] << ", group " << on[1] << ", members " << on[2] << ", others " << on[3]);
  CHECK(edits > 200);
}

TEST_CASE("VS.4b target: a solo let go or a deletion puts the tool away where a click would cut the whole mix") {
  Live s;
  s.name("Bass");
  s.tool("eq-line");
  s.d.click(s.at(200.0));
  REQUIRE(s.eqs(s.bass).size() == 1);
  REQUIRE(s.ctx.store().dispatch(doc::SetTrackSolo{s.bass, true}).ok());
  CHECK(s.chip() == "Bass: EQ");
  CHECK(s.w->tools().mode() == PlotMode::EqLine);
  // From one to the other: the tool goes along.
  REQUIRE(s.ctx.store().dispatch(doc::SetTrackSolo{s.pad, true}).ok());
  REQUIRE(s.ctx.store().dispatch(doc::SetTrackSolo{s.bass, false}).ok());
  CHECK(s.chip() == "Pad: new EQ");
  s.tool("eq-line");
  REQUIRE(s.w->tools().mode() == PlotMode::EqLine);
  REQUIRE(s.ctx.store().dispatch(doc::SetTrackSolo{s.pad, false}).ok());
  CHECK(s.chip() == "Master: new EQ");
  CHECK(s.w->tools().mode() == PlotMode::Find);
  s.d.click(s.at(200.0));  // (where the line was)
  CHECK(s.eqs(s.master()).empty());
  // The track that is drawn on goes.
  s.name("Pad");
  s.tool("eq-line");
  REQUIRE(s.ctx.store().dispatch(doc::RemoveTrack{s.pad}).ok());
  s.port.changed();
  CHECK(s.w->tools().mode() == PlotMode::Find);
  // A track more in what is drawn on: the tool stays.
  s.tool("eq-line");
  CHECK(s.chip() == "Master: new EQ");
  (void)s.add("New", doc::TrackKind::Audio);
  s.port.changed();
  CHECK(s.w->tools().mode() == PlotMode::EqLine);
}

TEST_CASE("visualizer target: whatever the user clicks to see more puts the tool away; to see less keeps it") {
  Live s;
  const auto held = [&] { return s.w->tools().mode() == PlotMode::EqLine; };
  const auto nothingCut = [&](doc::TrackId t) {
    s.d.click(s.at(200.0));
    CHECK(s.eqs(t).empty());
  };
  const auto back = [&] { s.d.click(vtest::centre(s.w->back().backRect())); };
  // Further in, name by name, and from one to another.
  s.tool("eq-line");
  s.name("Drums", true);
  CHECK((held() && s.chip() == "Drums: new EQ"));
  s.name("Snare");
  CHECK((held() && s.chip() == "Snare: new EQ"));
  s.name("Kick");
  CHECK((held() && s.chip() == "Kick: new EQ"));
  // The name again: the group's.
  s.name("Kick");
  CHECK((!held() && s.chip() == "Drums: new EQ"));
  nothingCut(s.drums);
  // The way back, from the group to all of them.
  s.tool("eq-line");
  REQUIRE(held());
  back();
  CHECK((!held() && s.chip() == "Master: new EQ"));
  nothingCut(s.master());
  // The name of a track that is shown alone.
  s.tool("eq-line");
  s.name("Bass");
  REQUIRE((held() && s.chip() == "Bass: new EQ"));
  s.name("Bass");
  CHECK((!held() && s.chip() == "Master: new EQ"));
  nothingCut(s.master());
  // A row of the highlight's card is such a name.
  s.d.drag({s.w->print().xOfTick(kBeat), s.at(60.0).y}, {s.w->print().xOfTick(6.0 * kBeat), s.at(2000.0).y}, 6, mod::kShift);
  s.d.advance(0.3);
  const HighlightReadout& card = s.w->readout();
  const auto row = [&](const char* name) {
    for (size_t i = 0; i < card.rows().size(); ++i)
      if (card.rows()[i].name == name) return vtest::centre(card.rowRect(i));
    FAIL("no row " << name);
    return Vec2{};
  };
  s.d.click(row("Bass"));
  s.tool("eq-line");
  REQUIRE((held() && s.chip() == "Bass: new EQ"));
  s.d.click(row("Bass"));
  CHECK((!held() && s.chip() == "Master: new EQ"));
}

TEST_CASE("VS.4b target: a solo while a line is held: the tool, the strip and the picture agree on what is shown") {
  Live s;
  s.tool("eq-line");
  s.d.click(s.at(200.0));
  REQUIRE(s.eqs(s.master()).size() == 1);
  s.d.down(s.at(200.0));
  s.d.move(s.at(400.0));
  REQUIRE(s.ctx.store().inGesture());
  REQUIRE(s.ctx.store().dispatch(doc::SetTrackSolo{s.kick, true}).ok());
  CHECK_FALSE(s.ctx.store().inGesture());
  s.d.up(s.at(400.0));
  CHECK(s.w->lines().target().track == s.w->target().track);
  CHECK(s.chip() == (s.w->target().track == s.master() ? "Master: EQ" : "Kick: new EQ"));
  CHECK(s.w->drawn().size() == (s.w->target().track == s.master() ? 3u : 1u));  // (the return is silent)
  // The next click is a line.
  const size_t bands = s.eqs(s.master())[0].bands.size();
  s.d.click(s.at(3000.0));
  CHECK(s.eqs(s.master())[0].bands.size() == bands + 1);
}

TEST_CASE("VS.4b target: on the master a line goes before a limiter that is switched off, too") {
  for (const int limiters : {1, 2}) {
    CAPTURE(limiters);
    Live s;
    const doc::DeviceId first = test_blocks::addModule(s.ctx.store(), s.master(), "limiter");
    if (limiters == 2) (void)test_blocks::addModule(s.ctx.store(), s.master(), "limiter");
    const doc::DeviceId last = doc::mainPath(*s.ctx.doc(), *s.ctx.doc()->master).blocks.back()->id;
    REQUIRE(s.ctx.store().dispatch(doc::SetDeviceActive{last, false}).ok());
    s.tool("eq-line");
    s.d.click(s.at(1000.0));
    const doc::MainPath path = doc::mainPath(*s.ctx.doc(), *s.ctx.doc()->master);
    REQUIRE(path.blocks.size() == static_cast<size_t>(limiters) + 1);
    CHECK(path.blocks[0]->id == s.w->target().eq);  // (before both)
    CHECK(path.blocks[1]->id == first);
    CHECK(s.chip() == "Master: EQ");
    s.d.click(s.at(4000.0));  // the next line is on the same one, also once the limiter is on again
    REQUIRE(s.ctx.store().dispatch(doc::SetDeviceActive{last, true}).ok());
    s.d.click(s.at(8000.0));
    REQUIRE(s.eqs(s.master()).size() == 1);
    CHECK(s.eqs(s.master())[0].bands.size() == 3);
  }
}

TEST_CASE("VS.4b target: asked to draw on a frozen track the window says why it does not") {
  Live s;
  REQUIRE(s.ctx.store().dispatch(doc::SetTrackFrozen{s.bass, true}).ok());
  s.w->drawOn(s.bass, {});
  CHECK(s.w->tools().mode() == PlotMode::Find);
  CHECK(s.ctx.status().find("frozen") != std::string::npos);
}

// ---- the brush (VS.5) under the same changes ----------------------------------------------------------------------------------

namespace {

struct Brushed : Live {
  Brushed() {
    PaintSettings p = w->tools().settings();
    w->tools().setMode(PlotMode::EqBrush);
    p.strength = 6.0, p.size = 30.0, p.softness = 1.0;
    w->tools().setSettings(p);
    w->tools().setMode(PlotMode::Find);
  }
  EqBrushTool& brush() const { return w->brush(); }
  Vec2 on(double beat, double hz) const {
    const IRect r = w->print().plotRect();
    return {static_cast<float>(r.x + beat / 16.0 * r.w), w->print().yOfRow(dsp::sourceRowOf(static_cast<float>(hz)))};
  }
  size_t strokes(doc::TrackId t) const {
    size_t n = 0;
    for (const doc::PaintEq& e : eqs(t)) n += doc::paintedStrokes(e).size();
    return n;
  }
  void solo(doc::TrackId t, bool on) { REQUIRE(ctx.store().dispatch(doc::SetTrackSolo{t, on}).ok()); }
  // Some way to and fro: more than one turn of the fit.
  void scribble() {
    d.down(on(3, 200));
    for (int i = 1; i <= 10; ++i) d.move(on(3 + (i * 5) % 7, 80.0 * std::exp2(((i * 3) % 8) * 0.8)));
    d.up(on(6, 500));
  }
  // The strip's "New EQ at the end".
  void newEq() {
    d.click(vtest::centre(w->tools().eq().rect()));
    auto* m = dynamic_cast<Menu*>(layer->top());
    REQUIRE(m != nullptr);
    for (int32_t i = 0; i < static_cast<int32_t>(m->items().size()); ++i)
      if (m->items()[static_cast<size_t>(i)].label == "New EQ at the end") return d.click(vtest::centre(m->itemRect(i)));
    FAIL("no such item");
  }
  void land() {
    for (int n = 0; brush().waiting() > 0 && n < 100000; ++n) d.advance(0.016);
  }
};

}  // namespace

TEST_CASE("VS.5 target: a solo let go or a deletion puts the brush away; the strokes that waited are where they were painted") {
  Brushed s;
  s.solo(s.bass, true);
  s.tool("eq-brush");
  CHECK(s.chip() == "Bass: new EQ");
  s.brush().turnMs = 0.0;
  s.scribble();
  REQUIRE(s.brush().waiting() == 1);
  s.solo(s.bass, false);
  CHECK(s.w->tools().mode() == PlotMode::Find);
  CHECK(s.brush().waiting() == 0);  // (a solo is an edit: it finds them done)
  s.d.click(s.on(8, 300));
  CHECK(s.strokes(s.bass) == 1);
  CHECK(s.eqs(s.master()).empty());
  // The track is deleted while a stroke for it waits: it goes with it, and comes back with it.
  s.name("Pad");
  s.tool("eq-brush");
  s.scribble();
  REQUIRE(s.brush().waiting() == 1);
  REQUIRE(s.ctx.store().dispatch(doc::RemoveTrack{s.pad}).ok());
  s.port.changed();
  CHECK(s.w->tools().mode() == PlotMode::Find);
  CHECK(s.brush().waiting() == 0);
  REQUIRE(s.ctx.undo());
  CHECK(s.strokes(s.pad) == 1);
  REQUIRE(s.ctx.store().redo());
  s.port.changed();
  // From one solo to the other: each stroke on its own.
  s.solo(s.kick, true);
  s.tool("eq-brush");
  s.scribble();
  s.solo(s.snare, true), s.solo(s.kick, false);
  CHECK(s.strokes(s.kick) == 1);
  CHECK(s.w->tools().mode() == PlotMode::Find);  // (both were shown in between)
  s.tool("eq-brush");
  s.scribble();
  REQUIRE(s.brush().waiting() == 1);
  s.land();
  CHECK(s.strokes(s.kick) == 1);
  CHECK(s.strokes(s.snare) == 1);
}

TEST_CASE("VS.5 target: a solo while the brush is held: nothing lands, the tool, the strip and the picture agree") {
  for (const int what : {0, 1, 2, 3}) {  // painting; the selected stroke's strength; moving it; let go under a stroke that is held
    CAPTURE(what);
    Brushed s;
    if (what == 3) s.solo(s.bass, true);
    const doc::TrackId was = what == 3 ? s.bass : s.master();
    s.tool("eq-brush");
    s.brush().turnMs = 1e9;
    s.d.click(s.on(4, 300));
    REQUIRE(s.strokes(was) == 1);
    const std::vector<doc::PaintEq> eqs = s.eqs(was);
    ToolStrip& strip = s.w->tools();
    if (what == 0 || what == 3) {
      s.d.down(s.on(8, 300));
      s.d.move(s.on(9, 500));
      CHECK(s.brush().painting());
    } else {
      s.d.click(s.on(4, 300), mod::kCtrl);
      REQUIRE(s.brush().selected() != nullptr);
      if (what == 1) {
        PaintSettings p = strip.settings();
        p.strength = 12.0;
        strip.onSettings(ToolStrip::Phase::Begin);
        strip.setSettings(p);
        strip.onSettings(ToolStrip::Phase::Change);
        REQUIRE(s.ctx.store().inGesture());
      } else {
        s.d.down(s.on(4, 300), PointerButton::Left, mod::kCtrl);
        s.d.move(s.on(6, 600), mod::kCtrl);
        REQUIRE(s.brush().preview() != nullptr);
      }
    }
    what == 3 ? s.solo(s.bass, false) : s.solo(s.kick, true);
    CHECK_FALSE(s.ctx.store().inGesture());
    if (what == 1) strip.onSettings(ToolStrip::Phase::End);
    else s.d.move(s.on(9, 900)), s.d.up(s.on(9, 900));
    CHECK_FALSE(s.brush().painting());
    CHECK(s.brush().preview() == nullptr);
    CHECK(s.brush().waiting() == 0);
    CHECK(s.eqs(was) == eqs);
    CHECK(s.w->tools().mode() == (what == 3 ? PlotMode::Find : PlotMode::EqBrush));
    if (what != 3) CHECK(s.brush().target().track == s.w->target().track);
    const bool onMaster = s.w->target().track == s.master();
    CHECK(s.w->drawn().size() == (onMaster ? 3u : 1u));
    if (what == 3) {
      CHECK(onMaster);
      CHECK(s.chip().empty() == !s.w->tools().eq().visible());
      continue;
    }
    CHECK(s.chip() == (onMaster ? "Master: EQ" : "Kick: new EQ"));
    // The next stroke is where the strip says.
    const size_t kick = s.strokes(s.kick), master = s.strokes(s.master());
    s.d.click(s.on(12, 2000));
    CHECK(s.strokes(onMaster ? s.master() : s.kick) == (onMaster ? master : kick) + 1);
  }
}

TEST_CASE("VS.5 target: a new EQ that was asked for is made once, also when something else is shown before the stroke has landed") {
  Brushed s;
  const doc::DeviceId own = test_blocks::addModule(s.ctx.store(), s.bass, "eq");
  REQUIRE(own.valid());
  s.solo(s.bass, true);
  s.tool("eq-brush");
  s.newEq();
  REQUIRE(s.brush().target().fresh);
  s.brush().turnMs = 0.0;
  s.scribble();
  REQUIRE(s.brush().waiting() == 1);
  s.solo(s.bass, false);
  s.land();
  CHECK(s.eqs(s.bass).size() == 2);
  s.solo(s.bass, true);
  s.tool("eq-brush");
  s.scribble();
  s.land();
  CHECK(s.eqs(s.bass).size() == 2);
}

// ---- one EQ (VS.46) -----------------------------------------------------------------------------------------------------------

TEST_CASE("VS.46 target: with an imager put behind its EQ a track is drawn on as before, and two EQs that drawing made become the one that the strip names") {
  Brushed s;
  s.name("Bass");
  s.tool("eq-line");
  s.d.click(s.at(200.0));
  REQUIRE(s.eqs(s.bass).size() == 1);
  const doc::DeviceId first = s.w->target().eq;
  (void)test_blocks::addModule(s.ctx.store(), s.bass, "stereo_imager");
  const auto info = [&] { return s.w->tools().eq().text().info; };
  CHECK(s.chip() == "EQ \xC2\xB7 Bass");
  CHECK(info().find("before Stereo Imager on Bass") != std::string::npos);
  CHECK_FALSE(s.w->tools().eq().text().estimate);  // (the picture shows an edit of it as it would be at the end)
  s.d.click(s.at(3000.0));
  REQUIRE(s.eqs(s.bass).size() == 1);
  CHECK(s.eqs(s.bass)[0].bands.size() == 2);
  CHECK(info().find("puts the other EQ") == std::string::npos);

  // As a song has them from before: a second one, behind the imager.
  doc::BrushMask m(doc::EqBrush{kBeat, 1.0, 1.0, -9.0});
  m.moveTo(3.0 * kBeat, 1000.0);
  const doc::ops::EditResult more = doc::ops::paintStroke(*s.ctx.doc(), s.ctx.store().ids(), {s.bass, {}, true}, doc::fitBrush(m));
  REQUIRE(more.ok());
  REQUIRE(s.ctx.store().dispatch(more->command).ok());
  const doc::DeviceId second = more->devices.front();
  REQUIRE(s.ctx.store().dispatch(doc::SetDeviceSetting{second, std::string(doc::kEqPaintedSetting), 1.0}).ok());
  REQUIRE(s.eqs(s.bass).size() == 2);
  CHECK(info().find("puts the other EQ") != std::string::npos);
  // The menu ticks the one that will be used, also with the other one picked.
  const auto ticked = [&](int pick) {
    s.d.click(vtest::centre(s.w->tools().eq().rect()));
    auto* menu = dynamic_cast<Menu*>(s.layer->top());
    REQUIRE(menu != nullptr);
    REQUIRE(menu->items().size() >= 3);
    CHECK(menu->items()[0].checked);
    CHECK_FALSE(menu->items()[1].checked);
    CHECK(menu->items()[1].info.find("Drawing made this one too") != std::string::npos);
    if (pick >= 0) s.d.click(vtest::centre(menu->itemRect(pick)));
    else s.d.press("Escape");
  };
  ticked(1);
  CHECK(s.w->target().eq == second);
  ticked(-1);
  CHECK(info().find("before Stereo Imager on Bass") != std::string::npos);

  s.tool("eq-brush");
  CHECK(s.brush().target().eq == second);
  const size_t steps = s.ctx.store().history().cursor();
  s.d.down(s.on(8, 400));
  s.d.move(s.on(9, 500));
  s.d.up(s.on(9, 500));
  s.land();
  CHECK(s.ctx.store().history().cursor() == steps + 1);
  REQUIRE(s.eqs(s.bass).size() == 1);
  CHECK(s.eqs(s.bass)[0].id == first);
  CHECK(s.strokes(s.bass) == 2);
  CHECK(s.w->target().eq == first);
  CHECK(s.brush().target().eq == first);
  CHECK(s.brush().strokes().size() == 2);  // (both are there to be taken)
  CHECK(info().find("puts the other EQ") == std::string::npos);
  REQUIRE(s.ctx.undo());
  CHECK(s.eqs(s.bass).size() == 2);
  CHECK(s.strokes(s.bass) == 1);
}

// While the edit is sent the window hears of it, and the EQ that was picked is gone: what the track is drawn on without it is the user's own.
TEST_CASE("VS.46 target: a line drawn in the second of two EQs goes into the first, past an EQ of the user's own behind them, and is in hand") {
  Brushed s;
  s.name("Bass");
  s.tool("eq-line");
  s.d.click(s.at(200.0));
  const doc::DeviceId first = s.w->target().eq;
  REQUIRE(first.valid());
  (void)test_blocks::addModule(s.ctx.store(), s.bass, "stereo_imager");
  doc::ops::PaintBandEdit line;
  line.hz = 1000.0, line.gainDb = -9.0;
  const doc::ops::EditResult more = doc::ops::paintBands(*s.ctx.doc(), s.ctx.store().ids(), {s.bass, {}, true}, std::span(&line, 1), "EQ Line");
  REQUIRE(more.ok());
  REQUIRE(s.ctx.store().dispatch(more->command).ok());
  const doc::DeviceId second = more->devices.at(0), taken = more->devices.at(1);
  REQUIRE(s.ctx.store().dispatch(doc::SetDeviceSetting{second, std::string(doc::kEqPaintedSetting), 1.0}).ok());
  const doc::DeviceId own = test_blocks::addModule(s.ctx.store(), s.bass, "eq");
  REQUIRE(s.eqs(s.bass).size() == 3);
  REQUIRE(s.eqs(s.bass)[2].id == own);

  s.d.click(vtest::centre(s.w->tools().eq().rect()));
  auto* menu = dynamic_cast<Menu*>(s.layer->top());
  REQUIRE(menu != nullptr);
  s.d.click(vtest::centre(menu->itemRect(1)));
  REQUIRE(s.w->target().eq == second);
  s.d.click(s.at(1000.0));
  REQUIRE(s.w->lines().selected() == taken);

  const doc::Snapshot before = s.ctx.doc();
  const std::vector<doc::PaintEq> was = s.eqs(s.bass);
  const size_t steps = s.ctx.store().history().cursor();
  s.d.click(s.at(6000.0));
  CHECK(s.ctx.store().history().cursor() == steps + 1);
  CHECK_FALSE(s.ctx.store().inGesture());
  const std::vector<doc::PaintEq> now = s.eqs(s.bass);
  REQUIRE(now.size() == 2);
  CHECK(now[0].id == first);
  CHECK(now[1] == was[2]);  // (the user's)
  CHECK(now[1].id == own);
  REQUIRE(now[0].bands.size() == 3);
  CHECK(now[0].bands[0].id == was[0].bands[0].id);
  CHECK(now[0].bands[1].id == taken);
  const doc::PaintBand& drawn = now[0].bands[2];
  CHECK(std::fabs(std::log2(drawn.frequency.at(0.0) / 6000.0)) < 0.05);
  CHECK(s.w->lines().selected() == drawn.id);
  CHECK(s.w->lines().target().eq == first);
  CHECK(s.w->target().eq == first);
  REQUIRE(s.ctx.undo());
  CHECK(*s.ctx.doc() == *before);
}
