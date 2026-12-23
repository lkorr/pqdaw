// The Visualizer's parts together: what one of them does to what another one shows. (Each by itself: the other test_visualizer_*.)
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <string>

#include "../../src/views/src/visualizer/eq_brush_tool.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "pq/document/commands.h"
#include "visualizer_stage.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::visualizer;

namespace {

// Drums (Kick, Snare), Bass and Pad, with the chains of the master and of Drums. The port's list follows the document at once, as
// VisualizerService's does when it is asked; `changed` comes when the test says so.
struct Whole : vtest::Stage {
  static constexpr uint32_t kChains = 1000;  // the numbers of their prints, away from the tracks'
  ViewContext::Subscription sub;
  VisualizerWindow* w = nullptr;
  doc::TrackId drums, kick, snare, bass, pad;
  Whole() : vtest::Stage(1100, 600) {
    drums = add("Drums", doc::TrackKind::Group), kick = add("Kick", doc::TrackKind::Audio, drums), snare = add("Snare", doc::TrackKind::Audio, drums);
    bass = add("Bass", doc::TrackKind::Audio), pad = add("Pad", doc::TrackKind::Audio);
    list();
    sub = ctx.subscribe([this](const doc::StoreEvent&) { list(); });
    w = &open({0.0f, 0.0f, 1000.0f, 420.0f});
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
    port.chains.clear();
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track* parent) {
      if (t.kind == doc::TrackKind::Master) return;
      VisualizerSource s;
      s.source = t.id.value, s.track = t.id, s.name = t.name, s.rgb = 0x8499F0;
      if (parent != nullptr) s.parent = parent->id;
      s.group = t.kind == doc::TrackKind::Group;
      s.paint = std::make_shared<const PaintLog>(PaintLog{{1, {}}});
      const doc::TrackId into = parent != nullptr ? parent->id : ctx.doc()->master->id;
      VisualizerChain& c = port.chains[into.value];
      c.track = into;
      c.before = kChains + 4 * into.value, c.after = c.before + 1, c.gain = c.before + 2, c.added = c.before + 3;
      c.paint = s.paint;
      c.members.push_back(s.source);
      port.list.push_back(std::move(s));
    });
  }
  size_t named(const std::string& n) const {
    const auto& items = w->legend().items();
    const auto it = std::find_if(items.begin(), items.end(), [&](const Legend::Item& i) { return i.name == n; });
    REQUIRE_MESSAGE(it != items.end(), n);
    return static_cast<size_t>(it - items.begin());
  }
  Vec2 name(const std::string& n) const { return vtest::centre(w->legend().itemRect(named(n))); }
  void press(const char* button) {
    const Widget* b = w->find(button);
    if (b == nullptr) b = w->tools().find(button);
    REQUIRE_MESSAGE(b != nullptr, button);
    d.click(vtest::centre(b->rect()));
  }
  // Beside the names, over nothing.
  Vec2 beside() const { return {static_cast<float>(w->legend().rect().right()) - 2.0f, vtest::centre(w->legend().rect()).y}; }
  size_t dimmed() const {
    const auto s = w->print().sources();
    return static_cast<size_t>(std::count_if(s.begin(), s.end(), [](const PrintPicture::Source& x) { return x.dimmed; }));
  }
  Vec2 at(double beat, double hz) const {
    return {w->print().xOfTick(beat * static_cast<double>(kPpq)), w->print().yOfRow(dsp::sourceRowOf(static_cast<float>(hz)))};
  }
  // What the picture does to a track's sound around `beat`: the furthest any row is from its own level, dB.
  double mostDb(size_t source, double beat) const {
    const RowGainPtr g = w->print().sources()[source].now;
    if (g == nullptr) return 0.0;
    alignas(32) std::array<float, kRows> f{};
    (void)g->over(beat * static_cast<double>(kPpq), beat * static_cast<double>(kPpq) + static_cast<double>(dsp::PrintStore::kColumnTicks), f.data());
    double most = 0.0;
    for (const float v : f) most = std::max(most, std::fabs(10.0 * std::log10(static_cast<double>(std::max(v, 1e-12f)))));
    return most;
  }
  bool summed() const { return w->soundToggle(VisualizerWindow::Sound::Summed).enabled(); }
};

}  // namespace

TEST_CASE("visualizer whole: a name that is pointed at while the names change lets go of the others") {
  for (const int what : {0, 1, 2}) {
    CAPTURE(what);
    Whole s;
    s.d.move(s.name("Bass"));
    REQUIRE(s.dimmed() == 2);
    // From the keyboard or a controller: the hand rests.
    if (what == 0) REQUIRE(s.ctx.store().dispatch(doc::RenameTrack{s.pad, "Strings"}).ok());
    if (what == 1) (void)s.add("Lead", doc::TrackKind::Audio);
    if (what == 2) REQUIRE(s.ctx.store().dispatch(doc::RemoveTrack{s.drums}).ok());
    s.port.changed();
    s.d.advance(0.1);
    s.d.move(s.beside());
    CHECK(s.dimmed() == 0);
    s.d.move({900.0f, 590.0f});  // (out of the window)
    CHECK(s.dimmed() == 0);
    // It is there again at the next name.
    s.d.move(s.name("Bass"));
    CHECK(s.dimmed() == s.w->drawn().size() - 1);
    s.d.move(s.beside());
    CHECK(s.dimmed() == 0);
  }
}

TEST_CASE("visualizer whole: with After off again there is the sum, also when what the chain adds was looked at") {
  Whole s;
  s.press("summed");
  s.press("after");
  const uint32_t chain = Whole::kChains + 4 * s.ctx.doc()->master->id.value;
  REQUIRE(s.w->print().picture().chain().sum == chain + 1);
  s.d.click(s.name("Added"));
  REQUIRE_FALSE(s.summed());  // (that is one sound)
  s.press("after");
  CHECK(s.w->drawn().size() == 3);
  CHECK(s.summed());
  CHECK(s.w->print().picture().chain().sum == chain);
}

TEST_CASE("visualizer whole: a track that was shown alone goes into a group: all is shown, and their sum") {
  Whole s;
  s.press("summed");
  s.d.click(s.name("Pad"));
  REQUIRE(s.w->drawn().size() == 1);
  REQUIRE_FALSE(s.summed());
  doc::Track g = doc::makeTrack(s.ctx.store().ids().track(), doc::TrackKind::Group, "Keys");
  REQUIRE(s.ctx.store().dispatch(doc::GroupTracks{{s.pad}, std::make_shared<const doc::Track>(std::move(g))}).ok());
  s.port.changed();
  CHECK(s.w->drawn().size() == 3);
  CHECK(s.summed());
  CHECK(s.w->print().picture().chain().sum == Whole::kChains + 4 * s.ctx.doc()->master->id.value);
}

TEST_CASE("visualizer whole: between two strokes that wait for their bands the picture is as it was") {
  Whole s;
  for (const VisualizerSource& v : s.port.list) vtest::print(s.port.store, v.source, 1, "Pad", 0.0, 16.0);
  s.w->print().setTimeView(0.0, s.w->print().plotRect().w / (16.0 * static_cast<double>(kPpq)));
  s.d.click(s.name("Bass"));
  s.press("eq-brush");
  s.w->brush().turnMs = 0.0;  // (neither is found while this looks)
  s.d.drag(s.at(2.0, 400.0), s.at(3.0, 900.0));
  CHECK(s.mostDb(0, 2.5) > 1.0);
  CHECK(s.mostDb(0, 8.0) == 0.0);
  s.d.drag(s.at(13.0, 400.0), s.at(14.0, 900.0));
  REQUIRE(s.w->brush().waiting() == 2);
  REQUIRE(s.w->print().sources().size() == 1);
  for (double beat = 5.0; beat < 11.0; beat += 0.5) {
    CAPTURE(beat);
    CHECK(s.mostDb(0, 2.5) > 1.0);  // (looked at in between, as the picture does)
    CHECK(s.mostDb(0, 13.5) > 1.0);
    CHECK(s.mostDb(0, beat) == 0.0);
  }
}
