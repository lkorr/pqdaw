// VS.27: who shows a painted stroke, in one real window: the Visualizer (flat, 3D and Front), the EQ's panel and its open circuit in the
// Device view, the lane under the track in the arrangement. A stroke that comes into bands that are there, one that is changed, half erased
// or taken back is an Automation change and nothing else: no view is told more by it. So what is on the screen after each of them has to be
// what a new picture of everything would be: every pixel that is another one lies in what was painted again.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../../src/views/src/visualizer/print_pane.h"
#include "../../src/views/src/visualizer/turn_view.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "pq/document/devices.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/eq_eraser.h"
#include "pq/document/paint_eq.h"
#include "pq/ui/image.h"
#include "pq/ui/test_driver.h"
#include "pq/ui/widget.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/device_chain/device_chain.h"
#include "pq/views/fake_transport.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "pq/views/visualizer.h"
#include "views_test_util.h"
#include "visualizer_fixture.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::visualizer;

namespace {

constexpr auto kBeat = static_cast<double>(kPpq);

const doc::DeviceLibrary& library() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

bool inside(const IRect& r, int32_t x, int32_t y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }

struct Shown {
  FakeTransport transport;
  ViewContext ctx{transport};
  vtest::TestVisualizerPort port;
  TestDriver d{1700, 1300};
  std::unique_ptr<Shell> shell;
  ArrangementView* arr = nullptr;
  DeviceChainView* chain = nullptr;
  VisualizerWindow* w = nullptr;
  doc::TrackId a;
  doc::DeviceId eq;
  uint32_t flags = 0;  // of the edits since it was cleared
  ViewContext::Subscription sub;

  Shown() {
    ctx.setDeviceLibrary(&library());
    REQUIRE(project_patch::buildSketchProject(ctx.store()).ok());
    ctx.setVisualizerPort(&port);
    ctx.setShelved(kNothingShelved);  // SV.1: the EQ's panel and its circuit are looked at in the Device view
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    dynamic_cast<Splitter&>(*d.find("main/body")).setPosition(790.0f);
    arr = dynamic_cast<ArrangementView*>(shell->slot(ShellSlot::TrackArea).find("arrangement"));
    chain = findDeviceChain(*shell);
    REQUIRE(arr != nullptr);
    REQUIRE(chain != nullptr);
    a = arr->rows()[0].id;
    ctx.setSelectedTrack(a);
    ctx.setDetailVisible(true);
    ctx.setDetailMode(DetailMode::Device);
    d.tree().layoutNow();
    arr->setTimeView(0.0, 60.0 / kBeat);
    VisualizerSource source;
    source.track = a, source.name = "Pad", source.rgb = 0x8499F0;
    source.paint = std::make_shared<const PaintLog>(PaintLog{{1, {}}});  // (printed before there was an EQ)
    port.list.push_back(source);
    vtest::print(port.store, 0, 1, "Pad", 0.0, 20.0);
    stroke(2.0);  // (beats 1 to 7. The next one, from beat 9 on, goes into the same bands: right behind it, it would get a new one, a change of the structure)
    eq = doc::paintEq(*ctx.doc(), a)->id;
    // Its loudest band's gain, as a lane under the track; the playhead stands in the strokes to come, and the start marker, where Front
    // looks while nothing plays.
    ctx.showAutomation(a, doc::paintEq(*ctx.doc(), a)->bands[0].gain.lane->param);
    transport.setPlayheadTick(static_cast<Ticks>(12.0 * kBeat));
    ctx.setStartMarker(static_cast<Ticks>(12.0 * kBeat));
    ViewPrefs p = ctx.viewPrefs();
    p.visualizerX = 0.0f, p.visualizerY = 420.0f, p.visualizerW = 1700.0f, p.visualizerH = 360.0f, p.visualizerStereo = false;
    ctx.setViewPrefs(p);
    toggleVisualizer(shell->overlay(), ctx);
    w = findVisualizer(shell->overlay());
    REQUIRE(w != nullptr);
    d.tree().layoutNow();
    w->print().setTimeView(0.0, w->print().plotRect().w / (20.0 * kBeat));
    REQUIRE(chain->setCircuitOpen(eq, true));
    settle();
    sub = ctx.subscribe([this](const doc::StoreEvent& e) { flags |= e.changes.flags; });
  }
  ~Shown() { d.tree().setRoot(std::make_unique<Widget>()); }

  void dispatch(const doc::ops::EditResult& r) {
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? "" : r.error().message));
    REQUIRE(!r->empty());
    REQUIRE(ctx.store().dispatch(r->command).ok());
  }
  doc::BrushMask mask(const doc::EqBrush& b, double beat) const {
    doc::BrushMask m(b);
    m.moveTo(beat * kBeat, 500.0), m.moveTo((beat + 4.0) * kBeat, 700.0);
    return m;
  }
  void stroke(double beat) { dispatch(doc::ops::paintStroke(*ctx.doc(), ctx.store().ids(), a, doc::fitBrush(mask({kBeat, 0.6, 1.0, -12.0}, beat)))); }
  doc::PaintedStroke at(double beat) const {
    for (const doc::PaintedStroke& s : doc::paintedStrokes(*doc::paintEq(*ctx.doc(), a)))
      if (static_cast<double>(s.from) < (beat + 2.0) * kBeat && static_cast<double>(s.to) > (beat + 2.0) * kBeat) return s;
    FAIL("no stroke at beat " << beat);
    return {};
  }
  void erase(double beat) {
    const doc::BrushMask m = mask(doc::eraserBrush(kBeat, 0.8, 0.6), beat);
    doc::EraseJob job(ctx.doc(), doc::paintEq(*ctx.doc(), a), m, 0.5);
    REQUIRE(job.step(std::numeric_limits<double>::infinity()));
    dispatch(doc::ops::eraseStrokes(*ctx.doc(), ctx.store().ids(), a, job.take()));
  }

  // Frames until nothing moves any more (what lands eases in); what they paint again is kept.
  std::vector<ClipRect> painted;
  bool whole = false;
  void settle() {
    d.setFrameRate(30.0);
    for (int i = 0; i < 30; ++i) {
      d.tree().update(d.now() + 1.0 / 30.0);  // (at the time of the frame that comes: the frame itself clears what is marked)
      const Damage& m = d.tree().damage();
      whole = whole || m.full();
      painted.insert(painted.end(), m.rects().begin(), m.rects().end());
      d.advance(1.0 / 30.0);
    }
  }
  Image all() {
    d.tree().invalidateAll();
    auto img = d.render();
    REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
    return std::move(*img);
  }

  // The places of it: the plot, the EQ's panel, its circuit, the lane.
  struct Place {
    std::string name;
    IRect rect, without;
    int moved = 0;
  };
  std::vector<Place> places() {
    const Widget* frame = chain->frameOf(eq);
    const project_patch::ProjectPatchView* circuit = chain->circuitOf(eq);
    REQUIRE(frame != nullptr);
    REQUIRE(circuit != nullptr);
    REQUIRE(arr->laneRows().size() == 1);
    return {{"the Visualizer", w->print().plotRect(), {}}, {"the EQ's panel", frame->rect(), circuit->rect()}, {"the circuit", circuit->rect(), {}}, {"the lane", arr->laneRect(0), {}}};
  }
};

}  // namespace

TEST_CASE("VS.27 a stroke shown: one more, one changed, half erased, taken back: whoever shows it is painted again, and knows no more than that it is automation") {
  Shown s;
  Image before = s.all();
  const uint64_t built = s.chain->circuitOf(s.eq)->stats().rebuilds;
  const auto check = [&](const std::string& what, auto&& edit) {
    CAPTURE(what);
    s.painted.clear(), s.whole = false, s.flags = 0;
    edit();
    s.settle();
    CHECK(s.flags == doc::kChangeAutomation);
    CHECK_FALSE(s.whole);  // (else this says nothing)
    Image after = s.all();
    std::vector<Shown::Place> places = s.places();
    int missed = 0;
    for (uint32_t y = 0; y < after.height; ++y)
      for (uint32_t x = 0; x < after.width; ++x) {
        const uint8_t *p = before.pixel(x, y), *q = after.pixel(x, y);
        if (std::abs(p[0] - q[0]) <= 2 && std::abs(p[1] - q[1]) <= 2 && std::abs(p[2] - q[2]) <= 2) continue;
        const auto px = static_cast<int32_t>(x), py = static_cast<int32_t>(y);
        for (Shown::Place& at : places) at.moved += inside(at.rect, px, py) && !inside(at.without, px, py) ? 1 : 0;
        if (std::none_of(s.painted.begin(), s.painted.end(), [&](const ClipRect& r) { return px >= r.x0 && py >= r.y0 && px < r.x1 && py < r.y1; })) {
          if (missed++ == 0) MESSAGE(what << ": " << px << ", " << py << " is another one and was not painted again");
        }
      }
    CHECK(missed == 0);
    for (const Shown::Place& at : places) {
      INFO(at.name);
      CHECK(at.moved > 20);
    }
    before = std::move(after);
  };
  // Flat, all of them. The playhead is at beat 12, in the middle of the stroke that comes and goes.
  check("another stroke", [&] { s.stroke(10.0); });
  check("made weaker", [&] { s.dispatch(doc::ops::setStrokeDb(*s.ctx.doc(), s.ctx.store().ids(), s.a, s.at(10.0), -5.0)); });
  check("half erased", [&] { s.erase(10.0); });
  check("taken back", [&] { REQUIRE(s.ctx.store().undo()); });
  for (const TurnMode m : {TurnMode::Turned, TurnMode::Front}) {
    CAPTURE(static_cast<int>(m));
    s.w->turn().setMode(m, false);
    s.settle();
    before = s.all();
    check("half erased", [&] { s.erase(10.0); });
    check("taken back", [&] { REQUIRE(s.ctx.store().undo()); });
  }
  CHECK(s.chain->circuitOf(s.eq)->stats().rebuilds == built);
}
