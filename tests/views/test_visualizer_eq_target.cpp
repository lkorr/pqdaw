// VS.4b, the second review: whose EQ an edit lands on while what is shown changes under it.
#include <doctest/doctest.h>

#include <algorithm>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "../../src/views/src/visualizer/eq_lines.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "../support/blocks.h"
#include "pq/document/commands.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/paint_eq.h"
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
  std::string chip() { return w->tools().eq().visible() ? w->tools().eq().text().name : std::string(); }
  std::string nameOf(doc::TrackId t) const {
    if (ctx.doc()->master && ctx.doc()->master->id == t) return "Master";
    const doc::Track* at = doc::findTrackPtr(*ctx.doc(), t);
    return at != nullptr ? at->name : std::string("gone");
  }
  std::vector<doc::PaintEq> eqs(doc::TrackId t) const { return doc::paintEqs(*ctx.doc(), t); }
  doc::TrackId master() const { return ctx.doc()->master->id; }
};

// The tracks whose blocks or lanes differ.
std::vector<doc::TrackId> edited(const doc::Snapshot& a, const doc::Snapshot& b) {
  std::vector<doc::TrackId> out;
  if (a == b) return out;
  doc::forEachTrack(*b, [&](const doc::Track& t, const doc::Track*) {
    const doc::Track* was = doc::findTrackPtr(*a, t.id);
    if (was == nullptr || was->devices != t.devices || was->lanes != t.lanes) out.push_back(t.id);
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
        CHECK(said.ends_with("\xC2\xB7 " + s.nameOf(t) + (said.ends_with("(off)") ? " (off)" : "")));
        ++edits;
        ++on[t == s.master() ? 0 : t == s.drums ? 1 : t == s.kick || t == s.snare ? 2 : 3];
      }
    };
    for (int step = 0; step < 60; ++step) {
      CAPTURE(step);
      if (!visualizerOpen(*s.from)) break;  // (Esc, with nothing left to let go of)
      const Vec2 p = s.at(80.0 * std::exp2(0.1 * pick(70)));
      switch (pick(12)) {
        case 0: if (const auto& items = s.w->legend().items(); !items.empty()) s.d.click(vtest::centre(s.w->legend().itemRect(static_cast<size_t>(pick(static_cast<int>(items.size())))))); break;
        case 1: if (const auto& items = s.w->legend().items(); !items.empty()) s.d.doubleClick(vtest::centre(s.w->legend().itemRect(static_cast<size_t>(pick(static_cast<int>(items.size())))))); break;
        case 2:
        case 3: elsewhere(); break;
        case 4: s.d.press("Escape"); break;
        case 5: { const auto all = tracks(); s.w->drawOn(all[static_cast<size_t>(pick(static_cast<int>(all.size())))], {}); break; }
        case 6: input([&] { s.d.press("Delete"); }); break;
        case 7: input([&] { s.d.wheel(p, 1.0f); }); break;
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
      if (!s.w->tools().eq().visible()) continue;
      const bool line = s.w->tools().mode() == PlotMode::EqLine;
      const std::string tool = s.nameOf(s.w->lines().target().track), window = s.nameOf(s.w->target().track), strip = s.chip();
      CAPTURE(strip);
      CAPTURE(line);
      CHECK(tool == (line ? window : std::string("gone")));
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
  CHECK(s.chip() == "EQ \xC2\xB7 Bass");
  CHECK(s.w->tools().mode() == PlotMode::EqLine);
  // From one to the other: the tool goes along.
  REQUIRE(s.ctx.store().dispatch(doc::SetTrackSolo{s.pad, true}).ok());
  REQUIRE(s.ctx.store().dispatch(doc::SetTrackSolo{s.bass, false}).ok());
  CHECK(s.chip() == "New EQ \xC2\xB7 Pad");
  s.tool("eq-line");
  REQUIRE(s.w->tools().mode() == PlotMode::EqLine);
  REQUIRE(s.ctx.store().dispatch(doc::SetTrackSolo{s.pad, false}).ok());
  CHECK(s.chip() == "New EQ \xC2\xB7 Master");
  CHECK(s.w->tools().mode() == PlotMode::Find);
  s.d.click(s.at(200.0));  // (where the line was)
  CHECK(s.eqs(s.master()).empty());
  // The track that is drawn on goes.
  s.name("Pad");
  s.tool("eq-line");
  REQUIRE(s.ctx.store().dispatch(doc::RemoveTrack{s.pad}).ok());
  s.port.changed();
  CHECK(s.w->tools().mode() == PlotMode::Find);
  // What the user does in the window keeps the tool.
  s.name("Bass");
  s.tool("eq-line");
  s.name("Bass");
  CHECK(s.chip() == "New EQ \xC2\xB7 Master");
  CHECK(s.w->tools().mode() == PlotMode::EqLine);
  (void)s.add("New", doc::TrackKind::Audio);
  s.port.changed();
  CHECK(s.w->tools().mode() == PlotMode::EqLine);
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
  CHECK(s.chip() == (s.w->target().track == s.master() ? "EQ \xC2\xB7 Master" : "New EQ \xC2\xB7 Kick"));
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
    CHECK(s.chip() == "EQ \xC2\xB7 Master");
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
