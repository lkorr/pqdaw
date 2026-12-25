// VS.4 / VS.4b, what goes wrong in practice with the EQ in the Visualizer (its gestures and its picture: test_eq_lines.cpp).
//   the lines    over bands that do nothing yet, the strip over a band it cannot show, the wheel after an undo, whose the Delete
//                and the Esc keys are, a hand that slips, a take that is recording
//   the picture  one column that holds parts heard through different EQs, a drag over more columns than one look recolours,
//                what is known of an EQ and what is not, what was cut away, an EQ over all sources, a Mix
//   the window   whose EQ it is for what is shown, the menu in the strip, the card's EQ buttons, opened from an EQ, the narrowest
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <complex>
#include <memory>
#include <numbers>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "../../src/views/src/visualizer/eq_brush_tool.h"
#include "../../src/views/src/visualizer/eq_lines.h"
#include "../../src/views/src/visualizer/eq_shape.h"
#include "../../src/views/src/visualizer/highlight_readout.h"
#include "../../src/views/src/visualizer/pointer_box.h"
#include "../../src/views/src/visualizer/print_picture.h"
#include "../../src/views/src/visualizer/source_eq.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "pq/document/commands.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/paint_eq.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/fake_transport.h"
#include "pq/views/visualizer.h"
#include "pq/dsp/svf_design.h"
#include "../support/blocks.h"
#include "../ui/golden_check.h"
#include "visualizer_fixture.h"
#include "visualizer_stage.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::visualizer;
using pq::dsp::PrintStore;
using pq::views::vtest::TestVisualizerPort;

namespace {

constexpr double kBeat = static_cast<double>(kPpq);

// One track, printed for 16 beats, in a window with the line tool in hand.
struct Lines {
  FakeTransport transport;
  ViewContext ctx{transport};
  TestVisualizerPort port;
  TestDriver d;
  VisualizerWindow* w = nullptr;
  doc::TrackId a;
  explicit Lines(uint32_t width = 1000) : d(width, 420) {
    ctx.newProject();
    std::vector<doc::TrackId> old;
    for (const doc::TrackPtr& t : ctx.doc()->tracks) old.push_back(t->id);
    for (const doc::TrackId t : old) REQUIRE(ctx.store().dispatch(doc::RemoveTrack{t}).ok());
    ctx.setVisualizerPort(&port);
    auto& root = d.setRoot<Widget>("root");
    root.setLayout(LayoutKind::Stack);
    Widget& from = root.add<Widget>("app");
    root.add<OverlayLayer>("overlay");
    d.tree().layoutNow();
    doc::Track t = doc::makeTrack(ctx.store().ids().track(), doc::TrackKind::Audio, "Pad");
    a = t.id;
    REQUIRE(ctx.store().dispatch(doc::AddTrack{std::make_shared<const doc::Track>(std::move(t)), {}}).ok());
    VisualizerSource s;
    s.track = a, s.name = "Pad", s.rgb = 0x8499F0;
    s.paint = std::make_shared<const PaintLog>(PaintLog{{1, {}}});
    port.list.push_back(s);
    vtest::print(port.store, 0, 1, "Pad", 0.0, 16.0);
    ViewPrefs p = ctx.viewPrefs();
    p.visualizerX = p.visualizerY = 0.0f, p.visualizerW = static_cast<float>(width), p.visualizerH = 420.0f, p.visualizerStereo = false;
    ctx.setViewPrefs(p);
    toggleVisualizer(from, ctx);
    w = findVisualizer(from);
    REQUIRE(w != nullptr);
    d.tree().layoutNow();
    w->print().setTimeView(0.0, w->print().plotRect().w / (16.0 * kBeat));
    d.advance(0.1);
    press("eq-line");
  }
  ~Lines() { d.tree().setRoot(std::make_unique<Widget>()); }
  static Vec2 centre(const IRect& r) { return {static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)}; }
  Widget* control(const char* name) {
    Widget* c = w->tools().find(name);
    REQUIRE(c != nullptr);
    return c;
  }
  void press(const char* name) { d.click(centre(control(name)->rect())); }
  Vec2 at(double hz) { return {static_cast<float>(centre(w->print().plotRect()).x), w->print().yOfRow(dsp::sourceRowOf(static_cast<float>(hz)))}; }
  std::vector<doc::PaintBand> bands() const {
    const auto e = doc::paintEq(*ctx.doc(), a);
    return e ? e->bands : std::vector<doc::PaintBand>{};
  }
  // Another hand's edit: the EQ's own panel.
  doc::DeviceId elsewhere(const doc::ops::PaintBandEdit& e) {
    const auto r = doc::ops::paintBands(*ctx.doc(), ctx.store().ids(), a, std::span(&e, 1), "Elsewhere");
    REQUIRE(r.ok());
    REQUIRE(ctx.store().dispatch(r->command).ok());
    return r->devices.at(1);
  }
  bool elsewhereAll(const doc::ops::PaintBandEdit& e) {
    const auto r = doc::ops::paintBands(*ctx.doc(), ctx.store().ids(), a, std::span(&e, 1), "Elsewhere");
    REQUIRE(r.ok());
    return ctx.store().dispatch(r->command).ok();
  }
  doc::DeviceId band(double hz, double q, double db) {
    doc::ops::PaintBandEdit e;
    e.hz = hz, e.q = q, e.gainDb = db;
    return elsewhere(e);
  }
  const doc::PaintBand& of(doc::DeviceId id) {
    now = bands();
    const auto it = std::find_if(now.begin(), now.end(), [&](const doc::PaintBand& b) { return b.id == id; });
    REQUIRE(it != now.end());
    return *it;
  }
  std::vector<doc::PaintBand> now;
};

// The same factor in every row.
struct Plain final : RowGain {
  explicit Plain(float g) : rows(kRows) { std::fill_n(rows.data(), kRows, g); }
  const float* still() const noexcept override { return rows.data(); }
  uint32_t over(double, double, float* out) const noexcept override {
    std::copy_n(rows.data(), kRows, out);
    return 0;
  }
  AlignedBuffer<float> rows;
};

// Every row at `power`, over the grid columns [c0, c1), printed at `revision`.
void fill(PrintStore& s, uint32_t source, int64_t c0, int64_t c1, uint32_t revision, float power) {
  dsp::SourceColumn c;
  c.silent = false;
  c.power.fill(power);
  s.write(source, static_cast<double>(c0 * PrintStore::kColumnTicks), static_cast<double>(c1 * PrintStore::kColumnTicks), revision, c);
  s.flush(source);
}

}  // namespace

TEST_CASE("VS.4 lines: a band that does nothing is no line: a click beside it draws one") {
  Lines s;
  const doc::DeviceId idle = s.band(1000.0, 0.7, 0.0);  // as the four of a new EQ
  s.d.click(s.at(1000.0));
  REQUIRE(s.bands().size() == 2);
  CHECK(s.of(idle).gain.at(0.0) == doctest::Approx(0.0));
  const doc::DeviceId drawn = s.w->lines().selected();
  CHECK(drawn != idle);
  CHECK(s.of(drawn).gain.at(0.0) == doctest::Approx(-6.0).epsilon(0.01));  // (what a line begins with)
  // One that is turned down to nothing while it is in hand stays in hand.
  doc::ops::PaintBandEdit e;
  e.band = drawn, e.gainDb = 0.0;
  (void)s.elsewhere(e);
  s.d.drag(s.at(1000.0), s.at(3000.0));
  CHECK(s.bands().size() == 2);
  CHECK(s.of(drawn).frequency.at(0.0) == doctest::Approx(3000.0).epsilon(0.05));
}

TEST_CASE("VS.4 lines: turning one control of the strip leaves the band's other one alone") {
  Lines s;
  const doc::DeviceId faint = s.band(1000.0, 1.0, 0.3);  // weaker than the strip shows
  s.d.click(s.at(1000.0));
  REQUIRE(s.w->lines().selected() == faint);
  const Vec2 width = Lines::centre(s.control("width")->rect());
  s.d.down(width);
  s.d.move({width.x, width.y - 30.0f});
  s.d.up({width.x, width.y - 30.0f});
  CHECK(widthOfQ(s.of(faint).q.at(0.0)) > 1.05 * widthOfQ(1.0));
  CHECK(s.of(faint).gain.at(0.0) == doctest::Approx(0.3).epsilon(0.05));
  const doc::DeviceId sharp = s.band(6000.0, 39.0, -6.0);  // narrower than the strip shows
  s.d.click(s.at(6000.0));
  REQUIRE(s.w->lines().selected() == sharp);
  auto* strength = dynamic_cast<Fader*>(s.control("strength"));
  REQUIRE(strength != nullptr);
  const Vec2 thumb = Lines::centre(strength->thumbRect());
  s.d.down(thumb);
  s.d.move({thumb.x + 10.0f, thumb.y});
  s.d.up({thumb.x + 10.0f, thumb.y});
  CHECK(s.of(sharp).gain.at(0.0) < -6.5);
  CHECK(s.of(sharp).q.at(0.0) == doctest::Approx(39.0).epsilon(0.01));
}

TEST_CASE("VS.4 lines: the wheel goes on from the width there is, also after an undo") {
  Lines s;
  s.d.click(s.at(1000.0));
  const doc::DeviceId line = s.w->lines().selected();
  const double before = widthOfQ(s.of(line).q.at(0.0));
  for (int i = 0; i < 4; ++i) s.d.wheel(s.at(1000.0), 1.0f);
  CHECK(widthOfQ(s.of(line).q.at(0.0)) == doctest::Approx(2.0 * before).epsilon(0.02));
  REQUIRE(s.ctx.store().undo());
  CHECK(widthOfQ(s.of(line).q.at(0.0)) == doctest::Approx(before).epsilon(0.01));
  s.d.wheel(s.at(1000.0), 1.0f);
  CHECK(widthOfQ(s.of(line).q.at(0.0)) == doctest::Approx(std::exp2(EqLines::kWidthPerNotch) * before).epsilon(0.02));
}

TEST_CASE("VS.4 lines: Delete takes the selected line away, also after the strip was turned") {
  for (const char* name : {"strength", "width", "boost"}) {
    CAPTURE(name);
    Lines s;
    s.d.click(s.at(1000.0));
    s.d.click(s.at(1000.0));  // (picked up: the sides turn it)
    REQUIRE(s.bands().size() == 1);
    Widget* c = s.control(name);
    auto* f = dynamic_cast<Fader*>(c);
    const Vec2 p = Lines::centre(f != nullptr ? f->thumbRect() : c->rect());
    s.d.down(p);
    if (std::string(name) != "boost") s.d.move({p.x + 8.0f, p.y - 8.0f});
    s.d.up(p);
    s.d.press("Delete");
    CHECK(s.bands().empty());
  }
  // A click alone keeps the keys there: a width can be typed.
  Lines s;
  s.d.click(s.at(1000.0));
  s.press("width");
  s.d.press("2");
  s.d.press("Return");
  CHECK(widthOfQ(s.bands().at(0).q.at(0.0)) == doctest::Approx(2.0).epsilon(0.02));
}

TEST_CASE("VS.4 picture: a column that holds sound from before and after an edit shows each part through its own EQ") {
  // Heard flat, then from the middle of a coarse column on through a wide -20 dB, or the other way round; without the EQ now, all
  // of it is as loud.
  Lines s;
  REQUIRE(s.d.enableGpu().ok());
  (void)s.band(1000.0, 0.3, -20.0);
  const auto eq = std::make_shared<const doc::PaintEq>(*doc::paintEq(*s.ctx.doc(), s.a));
  const EqShape shape(*eq, s.ctx.sampleRate());
  REQUIRE(shape.still() != nullptr);
  REQUIRE(s.ctx.store().undo());
  REQUIRE_FALSE(doc::paintEq(*s.ctx.doc(), s.a).has_value());
  const IRect plot = s.w->print().plotRect();
  const int32_t y = static_cast<int32_t>(s.at(1000.0).y);
  uint32_t revision = 2;
  std::vector<PaintState> log{{1, {}}};
  for (const bool cutFirst : {false, true})
    for (const int level : {1, 2, 3}) {
      CAPTURE(cutFirst);
      CAPTURE(level);
      const int64_t width = PrintStore::span(static_cast<uint32_t>(level)), all = static_cast<int64_t>(plot.w) * width, edge = 486 * width + width / 2;  // (halfway between two bar lines)
      dsp::SourceColumn c;
      c.silent = false;
      const auto heard = [&](bool cut) {
        for (uint32_t r = 0; r < kRows; ++r) c.power[r] = 1e-5f * (cut ? shape.still()[r] : 1.0f);
        PaintState state{revision, {}};
        if (cut) state.eqs.push_back(eq);
        log.push_back(std::move(state));
      };
      heard(cutFirst);
      const auto ticks = [](int64_t column) { return static_cast<double>(column * PrintStore::kColumnTicks); };
      s.port.store.write(0, 0.0, ticks(edge), revision, c);
      s.port.store.flush(0);
      ++revision;
      heard(!cutFirst);
      s.port.store.write(0, ticks(edge), ticks(all), revision, c);
      s.port.store.flush(0);
      ++revision;
      s.port.list[0].paint = std::make_shared<const PaintLog>(log);
      s.port.changed();
      s.w->print().setTimeView(0.0, 0.95 / ticks(width));
      s.d.leave();
      Image img;
      for (int i = 0; i < 6; ++i) {
        auto r = s.d.render();
        REQUIRE(r.ok());
        img = std::move(*r);
      }
      const auto bright = [&](int32_t x) {
        const size_t at = (static_cast<size_t>(y) * img.width + static_cast<size_t>(x)) * 4;
        return static_cast<int>(img.rgba[at]) + img.rgba[at + 1] + img.rgba[at + 2];
      };
      const auto middle = plot.x + static_cast<int32_t>(0.95 * static_cast<double>(edge) / static_cast<double>(width));
      const int before = bright(middle - 5), after = bright(middle + 5);
      int most = 0;
      for (int32_t x = middle - 4; x <= middle + 4; ++x) most = std::max(most, std::abs(bright(x) - before));
      MESSAGE(std::string(cutFirst ? "cut first" : "flat first") << ", level " << level << ": before " << before << ", after " << after << ", farthest off beside the edit " << most);
      CHECK(before > 60);
      CHECK(std::abs(after - before) <= 12);
      CHECK(most <= 12);
    }
}

TEST_CASE("VS.4 picture: while a knob is dragged every part of the view follows, however many sources it shows") {
  constexpr uint32_t kSources = 16;
  PrintStore store;
  std::vector<PrintPicture::Source> shown(kSources);
  constexpr int64_t kColumns = 2048;
  for (uint32_t i = 0; i < kSources; ++i) {
    for (int64_t c = 0; c < kColumns; c += 64) fill(store, i, c, c + 64, 1, 1e-5f);
    shown[i].number = i, shown[i].colour = Oklch{0.7f, 0.1f, static_cast<float>(i)};
  }
  PrintPicture p;
  p.setSources(shown);
  PrintPicture::Span span;
  span.pxPerTick = 0.75 / static_cast<double>(PrintStore::kColumnTicks);
  span.x1 = 0.75f * static_cast<float>(kColumns);
  (void)p.sync(nullptr, store, span, PrintPicture::Look::All);
  // An EQ over all of them moves once a frame: at any place the picture is at most `lag` frames old.
  std::vector<int> seen(kColumns / 64, 0);
  int lag = 0;
  for (int frame = 1; frame <= 40; ++frame) {
    const auto now = std::make_shared<const Plain>(1.0f + 0.01f * static_cast<float>(frame));
    for (PrintPicture::Source& s : shown) s.now = now;
    p.setSources(shown);
    const uint64_t before = p.stats().columns;
    const PrintPicture::Change c = p.sync(nullptr, store, span, PrintPicture::Look::All);
    CHECK(c.any());
    CHECK(p.stats().columns > before);
    for (size_t k = 0; k < seen.size(); ++k)
      if (p.upToDate(static_cast<int64_t>(k) * 64 + 32)) seen[k] = frame;
    for (const int f : seen) lag = std::max(lag, frame - f);
  }
  MESSAGE("the oldest part of the picture while dragging over 16 sources: " << lag << " frames");
  CHECK(lag <= 12);
}

// VS.23: on a display with short frames a point that is dragged has a smaller part of the picture in each. What is around the hand is as it
// is now in every frame; the rest follows, and when the hand lets go all of it is what it would have been.
TEST_CASE("VS.23 picture: on a fast display what is around a dragged point follows at once, the rest in turn") {
  constexpr uint32_t kSources = 16;
  constexpr int64_t kColumns = 2048, kHand = 700;
  PrintStore store;
  std::vector<PrintPicture::Source> shown(kSources);
  for (uint32_t i = 0; i < kSources; ++i) {
    for (int64_t c = 0; c < kColumns; c += 64) fill(store, i, c, c + 64, 1, 1e-5f);
    shown[i].number = i, shown[i].colour = Oklch{0.7f, 0.1f, static_cast<float>(i)};
  }
  PrintPicture p, plain;
  PrintPicture::Span span;
  span.pxPerTick = 0.75 / static_cast<double>(PrintStore::kColumnTicks);
  span.x1 = 0.75f * static_cast<float>(kColumns);
  for (PrintPicture* q : {&p, &plain}) q->keepHeights(true), q->setSources(shown), (void)q->sync(nullptr, store, span, PrintPicture::Look::All);
  std::vector<int> seen(kColumns / 64, 0);
  int lag = 0, wrong = 0;
  uint64_t most = 0, all = 0;
  const auto move = [&](PrintPicture& q, int frame) {
    const auto now = std::make_shared<const Plain>(1.0f + 0.01f * static_cast<float>(frame));
    for (PrintPicture::Source& s : shown) s.now = now;
    q.setSources(shown);
    const uint64_t before = q.stats().cells;
    (void)q.sync(nullptr, store, span, PrintPicture::Look::All);
    return q.stats().cells - before;
  };
  for (int frame = 1; frame <= 60; ++frame) {
    const int64_t hand = frame <= 30 ? kHand : kHand + 40 * (frame - 30);  // (it stands, then it goes over the picture)
    p.hurry(PrintPicture::Hand{(static_cast<double>(hand) + 0.5) * static_cast<double>(PrintStore::kColumnTicks)});
    most = std::max(most, move(p, frame)), all = std::max(all, move(plain, frame));
    for (int64_t c = hand - 30; c <= hand + 30; ++c) wrong += p.upToDate(c) ? 0 : 1;
    for (size_t k = 0; k < seen.size(); ++k)
      if (p.upToDate(static_cast<int64_t>(k) * 64 + 32)) seen[k] = frame;
    for (const int f : seen) lag = std::max(lag, frame - f);
  }
  MESSAGE("a frame recolours at most " << most << " cells, " << all << " without the hurry; the oldest part: " << lag << " frames");
  CHECK(wrong == 0);
  CHECK(4 * most < 3 * all);  // (every source has a gain of its own here: a tile is more than the allowance. A line of one track: a ninth of it)
  CHECK(lag <= 30);
  // Let go: all of it comes, and it is the same picture.
  p.hurry(std::nullopt);
  for (int i = 0; i < 40; ++i) {
    const bool more = p.sync(nullptr, store, span, PrintPicture::Look::All).more, others = plain.sync(nullptr, store, span, PrintPicture::Look::All).more;
    if (!more && !others) break;
  }
  for (int64_t c = 0; c < kColumns; ++c) {
    REQUIRE(p.upToDate(c));
    REQUIRE(plain.upToDate(c));
    REQUIRE(std::equal(p.heights(c), p.heights(c) + kRows, plain.heights(c)));
  }
}

TEST_CASE("VS.23 picture: a loop's end and its beginning: around a dragged point first, and all of the rest gets its turn") {
  constexpr uint32_t kSources = 16;
  constexpr double kC = static_cast<double>(PrintStore::kColumnTicks);
  PrintStore store;
  std::vector<PrintPicture::Source> shown(kSources);
  for (uint32_t i = 0; i < kSources; ++i) {
    for (int64_t c = 0; c < 1088; c += 64) fill(store, i, c, c + 64, 1, 1e-5f);
    shown[i].number = i, shown[i].colour = Oklch{0.7f, 0.1f, static_cast<float>(i)};
  }
  // Longer than what is shown, but it has room in the ring: both lie where they are in the song, the later one first.
  REQUIRE(PrintPicture::shiftFor(800.0, 600.0) == 0);
  const std::array<PrintPicture::Piece, 2> pieces{{{700.0 * kC, 1000.0 * kC, 0}, {200.0 * kC, 500.0 * kC, 0}}};
  for (const double hand : {950.0, 300.0, 720.0}) {
    CAPTURE(hand);
    PrintPicture p;
    p.keepHeights(true), p.setSources(shown);
    for (int i = 0; i < 40 && p.sync(nullptr, store, pieces, 0.75 / kC, PrintPicture::Look::All, {}).more; ++i) {}
    p.hurry(PrintPicture::Hand{hand * kC, 0});
    std::array<int, 1024> seen{};
    int lag = 0;
    for (int frame = 1; frame <= 90; ++frame) {
      const auto now = std::make_shared<const Plain>(1.0f + 0.01f * static_cast<float>(frame));
      for (PrintPicture::Source& s : shown) s.now = now;
      p.setSources(shown);
      (void)p.sync(nullptr, store, pieces, 0.75 / kC, PrintPicture::Look::All, {});
      for (const PrintPicture::Piece& at : pieces)
        for (int64_t c = std::llround(at.from / kC); c < std::llround(at.to / kC); c += 10) {
          if (p.upToDate(c)) seen[static_cast<size_t>(c)] = frame;
          lag = std::max(lag, frame - seen[static_cast<size_t>(c)]);
        }
    }
    CHECK(lag <= 20);
  }
}

TEST_CASE("VS.4 highlight: its shares and the box at the pointer are of the sound through the EQs as they are now") {
  Lines s;
  // The Pad heard flat for 8 beats and through a cut for 8 more; the Keys beside it as loud as it was, without an EQ.
  const doc::DeviceId cut = s.band(1000.0, 1.0, -12.0);
  const auto eq = std::make_shared<const doc::PaintEq>(*doc::paintEq(*s.ctx.doc(), s.a));
  const EqShape shape(*eq, s.ctx.sampleRate());
  REQUIRE(shape.still() != nullptr);
  doc::Track t = doc::makeTrack(s.ctx.store().ids().track(), doc::TrackKind::Audio, "Keys");
  const doc::TrackId keys = t.id;
  REQUIRE(s.ctx.store().dispatch(doc::AddTrack{std::make_shared<const doc::Track>(std::move(t)), {}}).ok());
  VisualizerSource k;
  k.source = 1, k.track = keys, k.name = "Keys", k.rgb = 0x18ADC4;
  k.paint = std::make_shared<const PaintLog>(PaintLog{{1, {}}});
  s.port.list.push_back(k);
  s.port.list[0].paint = std::make_shared<const PaintLog>(PaintLog{{1, {}}, {2, {eq}}});
  fill(s.port.store, 1, 0, 16 * 48, 1, 1e-4f);
  fill(s.port.store, 0, 0, 8 * 48, 1, 1e-4f);
  dsp::SourceColumn c;
  c.silent = false;
  for (uint32_t i = 0; i < kRows; ++i) c.power[i] = 1e-4f * shape.still()[i];
  s.port.store.write(0, 8.0 * kBeat, 16.0 * kBeat, 2, c);
  s.port.store.flush(0);
  s.press("find"), s.press("find-region");  // (VS.39: else a drag paints; a box is meant)
  s.port.changed();
  s.d.advance(0.2);
  const auto share = [&] {
    const HighlightShares& h = s.w->readout().shares();
    for (const SourceShare& x : h.rows)
      if (s.w->legend().items()[x.source].name == "Pad") return static_cast<double>(x.share);
    return -1.0;
  };
  const auto place = [&](double beat, double hz) { return Vec2{s.w->print().xOfTick(beat * kBeat), s.at(hz).y}; };
  // Over the edge between the two, around the cut's middle: where g is what the EQ does to the power there now, g / (g + 1).
  s.d.drag(place(4.0, 900.0), place(12.0, 1111.0), 6, mod::kShift);
  s.d.advance(0.3);
  const auto expected = [&](const float* rows) {
    const auto a = static_cast<uint32_t>(dsp::sourceRowOf(900.0f)), b = static_cast<uint32_t>(dsp::sourceRowOf(1111.0f));
    double g = 0.0;
    for (uint32_t i = a; i <= b; ++i) g += rows != nullptr ? static_cast<double>(rows[i]) : 1.0;
    g /= static_cast<double>(b - a + 1);
    return g / (g + 1.0);
  };
  CHECK(share() == doctest::Approx(expected(shape.still())).epsilon(0.03));
  // The EQ goes: at once as loud as the Keys, without a note played.
  doc::ops::PaintBandEdit e;
  e.band = cut, e.remove = true;
  (void)s.elsewhereAll(e);
  s.d.advance(0.3);
  CHECK(share() == doctest::Approx(expected(nullptr)).epsilon(0.03));
  // And the box at the pointer: -40 dB where it was heard through the cut too.
  const auto told = [&](double beat) {
    s.d.move(place(beat, 1000.0));
    s.d.advance(0.05);
    for (const PointerLine& l : s.w->print().pointerLines())
      if (l.text == "Pad") return l.value;
    return std::string();
  };
  CHECK(told(3.0) == "\xE2\x88\x92" "40 dB");
  CHECK(told(14.0) == "\xE2\x88\x92" "40 dB");
}

// ---- the hand --------------------------------------------------------------------------------------------------------------------

TEST_CASE("VS.4b lines: a hand that slips moves nothing; past that the line is where the pointer has it") {
  Lines s;
  const doc::DeviceId line = s.band(1000.0, 1.0, -9.0);
  const Vec2 on = s.at(1000.0);
  const size_t before = s.ctx.store().history().cursor();
  s.d.down(on);
  s.d.move({on.x + 30.0f, on.y + 3.0f});
  s.d.up({on.x + 30.0f, on.y + 3.0f});
  CHECK(s.ctx.store().history().cursor() == before);
  CHECK(s.w->lines().selected() == line);
  CHECK(s.of(line).frequency.at(0.0) == doctest::Approx(1000.0).epsilon(0.005));
  const Vec2 from = s.at(s.of(line).frequency.at(0.0));
  s.d.down(from);
  const PlotMap m = s.w->print().plotMap();
  const auto higher = [&](float px) { return static_cast<double>(m.hzAt(m.yOfHz(1000.0f) - px)); };
  s.d.move({from.x, from.y - 14.0f});
  s.d.advance(0.02);  // (it follows once a frame: VS.23)
  CHECK(s.of(line).frequency.at(0.0) == doctest::Approx(higher(14.0f)).epsilon(0.01));
  s.d.move({from.x, from.y - 2.0f});  // (it is a drag now: it goes on below kSlip)
  s.d.up({from.x, from.y - 2.0f});
  CHECK(s.of(line).frequency.at(0.0) == doctest::Approx(higher(2.0f)).epsilon(0.01));
  CHECK(s.ctx.store().history().cursor() == before + 1);
}

TEST_CASE("VS.4b lines: a kind without a gain has no strength, but its slope (VS.42)") {
  Lines s;
  doc::ops::PaintBandEdit e;
  e.hz = 80.0, e.q = 0.71, e.type = static_cast<uint32_t>(dsp::SvfMode::Highpass);
  const doc::DeviceId low = s.elsewhere(e);
  s.d.click(s.at(80.0));
  REQUIRE(s.w->lines().selected() == low);
  for (const char* c : {"strength", "cut", "boost", "width"}) CHECK_FALSE(s.control(c)->visible());  // (gone, not grey: the slope is in their place)
  CHECK((s.control("slope")->visible() && s.control("slope")->enabled()));
  s.d.press("Escape");
  CHECK_FALSE(s.w->lines().selected().valid());
  CHECK(s.control("strength")->enabled());
}

TEST_CASE("VS.4b lines: drawn while automation is recorded they are knobs, no lanes") {
  Lines s;
  doc::RecordSettings r = s.ctx.doc()->record;
  r.automationArm = true;
  REQUIRE(s.ctx.store().dispatch(doc::SetRecordSettings{r}).ok());
  s.transport.record(0);
  REQUIRE(s.transport.recordingTick().has_value());
  s.d.drag(s.at(1000.0), s.at(2000.0));
  for (int i = 0; i < 3; ++i) s.d.wheel(s.at(s.bands().at(0).frequency.at(0.0)), 1.0f);
  s.press("boost"), s.press("cut");
  CHECK_FALSE(s.ctx.recordingAutomation());
  CHECK(s.ctx.takeRecordedAutomation(kPpq).empty());
  REQUIRE(s.bands().size() == 1);
  CHECK(s.bands()[0].still());
  // Another control's change is a touch as ever.
  REQUIRE(s.ctx.store().dispatch(doc::SetDeviceParam{s.bands()[0].gain.block, std::string(doc::kValueParam), 0.4}).ok());
  CHECK(s.ctx.recordingAutomation());
}

// ---- what is known of an EQ --------------------------------------------------------------------------------------------------------

namespace {

// An EQ of two bands, as the document of a revision has it.
struct Told {
  doc::DocumentStore store;
  doc::TrackId track;
  doc::DeviceId a, b, eq;
  Told() {
    doc::Track t = doc::makeTrack(store.ids().track(), doc::TrackKind::Audio, "A");
    track = t.id;
    REQUIRE(store.dispatch(doc::AddTrack{std::make_shared<const doc::Track>(std::move(t)), {}}).ok());
    a = line(300.0, -12.0), b = line(3000.0, -6.0);
    eq = doc::paintEq(*store.current(), track)->id;
  }
  doc::DeviceId line(double hz, double db) {
    doc::ops::PaintBandEdit e;
    e.hz = hz, e.q = 1.0, e.gainDb = db;
    return edit(e).at(1);
  }
  std::vector<doc::DeviceId> edit(const doc::ops::PaintBandEdit& e) {
    const auto r = doc::ops::paintBands(*store.current(), store.ids(), track, std::span(&e, 1), "EQ");
    REQUIRE(r.ok());
    REQUIRE(store.dispatch(r->command).ok());
    return r->devices;
  }
  void gain(doc::DeviceId band, double db) {
    doc::ops::PaintBandEdit e;
    e.band = band, e.gainDb = db;
    (void)edit(e);
  }
  std::shared_ptr<const doc::PaintEq> logged() const { return std::make_shared<const doc::PaintEq>(*doc::paintEq(*store.current(), {track, eq})); }
  // A cable from an LFO into the band's gain.
  void modulate(doc::DeviceId band) {
    const doc::DeviceId lfo = test_blocks::addModule(store, track, "lfo", doc::ops::kOffPath);
    REQUIRE(store.dispatch(doc::ops::connectDepthWire(*store.current(), store.ids(), lfo, "", doc::bandInfo(*store.current(), band)->gain, std::string(doc::kValueParam))->command).ok());
  }
  // How many dB the picture draws what was printed at `revision` over it, near `hz`.
  double change(const PaintLog& log, uint32_t revision, double hz, std::span<const doc::ParamRef> overridden = {}, double tick = 0.0, double late = 0.0, float pan = 0.0f) {
    VisualizerSource v;
    v.late = late;
    v.track = track, v.paint = std::make_shared<const PaintLog>(log);
    const uint32_t which = 0;
    PrintPicture::Source out;
    eqs.apply(store.current(), [this](doc::TrackId t) { return std::make_shared<const doc::TrackEqs>(doc::trackEqs(*store.current(), t)); }, 48000.0, overridden, std::span(&v, 1), std::span(&which, 1), {}, std::span(&out, 1));
    PrintPicture p;
    return static_cast<double>(p.changeDb(out, revision, tick, tick + 160.0, static_cast<uint32_t>(dsp::sourceRowOf(static_cast<float>(hz))), pan, out.over));
  }
  SourceEqs eqs;
};

}  // namespace

TEST_CASE("VS.4b eqs: what is not known of a band, now or then, leaves the others' prediction alone") {
  Told t;
  PaintLog log{{1, {}}, {2, {t.logged()}}};
  CHECK(t.change(log, 1, 300.0) == doctest::Approx(-12.2).epsilon(0.03));
  CHECK(t.change(log, 2, 300.0) == doctest::Approx(0.0));
  // An LFO turns the gain of b: what it does cannot be told, a's edits still can.
  t.modulate(t.b);
  CHECK(std::fabs(t.change(log, 2, 3000.0)) < 0.05);  // (as it was heard)
  t.gain(t.a, -3.0);
  CHECK(t.change(log, 2, 300.0) == doctest::Approx(9.0).epsilon(0.03));
  CHECK(std::fabs(t.change(log, 2, 3000.0)) < 0.2);
  // Printed so, then the cable goes again: b is what it is now in both, a what it was and is.
  log.push_back({3, {t.logged()}});
  t.gain(t.a, -6.0);
  REQUIRE(t.store.dispatch(doc::RemoveWire{[&] {
    for (const doc::Wire& w : *t.store.current()->wires)
      if (w.law == doc::WireLaw::Depth) return w.id;
    FAIL("no cable");
    return doc::WireId{};
  }()}).ok());
  REQUIRE(t.logged()->told());
  CHECK(t.change(log, 3, 300.0) == doctest::Approx(-3.0).epsilon(0.05));
  CHECK(std::fabs(t.change(log, 3, 3000.0)) < 0.2);
  // The band goes: what was heard of it then stays in the print, as nothing else can be told.
  doc::ops::PaintBandEdit e;
  e.band = t.b, e.remove = true;
  (void)t.edit(e);
  CHECK(std::fabs(t.change(log, 3, 3000.0)) < 0.2);
  CHECK(t.change(log, 2, 3000.0) == doctest::Approx(6.0).epsilon(0.05));  // (that one was known)
}

TEST_CASE("VS.27 eqs: a cable is seen when nothing but the cable moved; one on another track changes nothing here") {
  Told t;
  const PaintLog log{{1, {t.logged()}}};
  t.gain(t.b, -12.0);
  const doc::DeviceId lfo = test_blocks::addModule(t.store, t.track, "lfo", doc::ops::kOffPath);
  const double told = t.change(log, 1, 3000.0);
  CHECK(told == doctest::Approx(-6.0).epsilon(0.05));
  const auto connect = [&](doc::DeviceId from, doc::DeviceId to) {
    const auto r = doc::ops::connectDepthWire(*t.store.current(), t.store.ids(), from, "", to, std::string(doc::kValueParam));
    REQUIRE(r.ok());
    REQUIRE(t.store.dispatch(r->command).ok());
  };
  // Another track gets an EQ and an LFO on it, then a cable between them, on its own.
  const auto other = doc::ops::createTrack(*t.store.current(), t.store.ids(), doc::TrackKind::Audio, {}, "Other");
  REQUIRE(other.ok());
  REQUIRE(t.store.dispatch(other->command).ok());
  doc::ops::PaintBandEdit e;
  e.hz = 3000.0, e.q = 1.0, e.gainDb = -6.0;
  const auto band = doc::ops::paintBands(*t.store.current(), t.store.ids(), other->tracks[0], std::span(&e, 1), "EQ");
  REQUIRE(band.ok());
  REQUIRE(t.store.dispatch(band->command).ok());
  const doc::DeviceId theirs = test_blocks::addModule(t.store, other->tracks[0], "lfo", doc::ops::kOffPath);
  CHECK(t.change(log, 1, 3000.0) == told);
  connect(theirs, doc::bandInfo(*t.store.current(), band->devices.at(1))->gain);
  CHECK(t.change(log, 1, 3000.0) == told);
  // The same on this one: b cannot be told any more, and can again without it.
  connect(lfo, doc::bandInfo(*t.store.current(), t.b)->gain);
  CHECK(std::fabs(t.change(log, 1, 3000.0)) < 0.05);
  REQUIRE(t.store.undo());
  CHECK(t.change(log, 1, 3000.0) == doctest::Approx(told));
}

TEST_CASE("VS.15 eqs: what a lane does is drawn where the Track Delay puts it, in what was heard then and in what is now") {
  Told t;
  t.gain(t.a, 0.0), t.gain(t.b, 0.0);
  const auto beat = static_cast<double>(kPpq);
  const PaintLog flat{{1, {}}};
  doc::ops::PaintBandEdit e;
  e.hz = 1000.0, e.q = 1.0, e.gainDb = 0.0;
  doc::ops::PaintStretch s;
  const auto at = [](double beats, double db) { return doc::Breakpoint{static_cast<Ticks>(beats * kPpq), static_cast<float>(doc::paintPosition(doc::BandRole::Gain, db)), 0.0f, {}}; };
  s.gain = {at(7.5, 0.0), at(7.9, -12.0), at(8.1, -12.0), at(8.5, 0.0)};
  e.stretches = {s};
  (void)t.edit(e);
  for (const double late : {0.0, 0.5, -0.5}) {  // seconds: a beat
    CAPTURE(late);
    const double there = 8.0 + 2.0 * late;
    CHECK(t.change(flat, 1, 1000.0, {}, there * beat, late) == doctest::Approx(-12.0).epsilon(0.03));
    for (const double beats : {there - 1.0, there + 1.0}) CHECK(std::fabs(t.change(flat, 1, 1000.0, {}, beats * beat, late)) < 0.05);
    // Heard through it: as it was printed. Undone after that: louder where it was heard, and only there.
    const PaintLog heard{{1, {t.logged()}}};
    CHECK(t.change(heard, 1, 1000.0, {}, there * beat, late) == doctest::Approx(0.0));
    REQUIRE(t.store.undo());
    CHECK(t.change(heard, 1, 1000.0, {}, there * beat, late) == doctest::Approx(12.0).epsilon(0.03));
    CHECK(std::fabs(t.change(heard, 1, 1000.0, {}, (there + 1.0) * beat, late)) < 0.05);
    REQUIRE(t.store.redo());
  }
  // The tempo moves what is that many seconds away.
  (void)t.change(flat, 1, 1000.0, {}, 0.0, 0.5);
  CHECK_FALSE(t.eqs.moved(*t.store.current(), {}));
  REQUIRE(t.store.dispatch(doc::SetTempoMap{{TempoPoint{0, 60.0}}}).ok());
  CHECK(t.eqs.moved(*t.store.current(), {}));
  CHECK(t.change(flat, 1, 1000.0, {}, 8.5 * beat, 0.5) == doctest::Approx(-12.0).epsilon(0.03));
}

TEST_CASE("VS.15 lane time: there and back is the same tick, over tempo changes too; what is without end stays it") {
  auto timeline = std::make_shared<doc::Timeline>();
  CHECK(LaneTime(timeline, 0.0).none());
  CHECK(LaneTime(timeline, 0.5).heard(100.0) == doctest::Approx(100.0 + static_cast<double>(kPpq)));
  CHECK(LaneTime(timeline, 0.5) == LaneTime(std::make_shared<doc::Timeline>(), 0.5));
  timeline->tempo = {{0, 120.0, TempoCurve::Linear}, {8 * kPpq, 60.0, TempoCurve::Step}, {16 * kPpq, 180.0, TempoCurve::Step}};
  auto map = TempoMap::create(timeline->tempo);
  REQUIRE(map.ok());
  timeline->tempoMap = std::move(map.value());
  const TempoMap& tempo = timeline->tempoMap;
  for (const double late : {0.7, -0.7}) {
    const LaneTime t(timeline, late);
    CHECK_FALSE(t.none());
    for (double beat = 2.0; beat < 24.0; beat += 0.37) {
      const double tick = std::floor(beat * static_cast<double>(kPpq));
      CAPTURE(beat);
      CHECK(t.lane(t.heard(tick)) == doctest::Approx(tick).epsilon(1e-6));
      CHECK(tempo.ticksToSeconds(static_cast<Ticks>(std::llround(t.heard(tick)))) - tempo.ticksToSeconds(static_cast<Ticks>(tick)) == doctest::Approx(late).epsilon(1e-3));
    }
    CHECK(t.heard(std::numeric_limits<double>::infinity()) == std::numeric_limits<double>::infinity());
  }
}

TEST_CASE("VS.4b eqs: a lane that is overridden by hand is drawn as its knob") {
  Told t;
  const doc::DeviceId gain = doc::bandInfo(*t.store.current(), t.a)->gain;
  auto lane = std::make_shared<doc::AutomationLane>();
  lane->id = t.store.ids().lane();
  lane->param = doc::ParamRef::device(gain, doc::kValueParam);
  lane->paramName = std::string(doc::kValueParam);
  lane->points = {{0, static_cast<float>(doc::paintPosition(doc::BandRole::Gain, 0.0)), 0.0f, t.store.ids().breakpoint()}};
  REQUIRE(t.store.dispatch(doc::AddAutomationLane{t.track, lane}).ok());
  const PaintLog log{{1, {}}};
  CHECK(std::fabs(t.change(log, 1, 300.0)) < 0.3);
  const doc::ParamRef by[] = {lane->param};
  CHECK(t.eqs.moved(*t.store.current(), by));
  CHECK(t.change(log, 1, 300.0, by) == doctest::Approx(-12.2).epsilon(0.03));
  CHECK(std::fabs(t.change(log, 1, 300.0)) < 0.3);
}

TEST_CASE("VS.4b eqs: an EQ with its Mix down is the dry sound and the filtered one, with their phases") {
  Told t;
  REQUIRE(t.store.dispatch(doc::ops::setGroupMix(*t.store.current(), t.store.ids(), t.eq, 0.4)->command).ok());
  const doc::PaintEq eq = *t.logged();
  REQUIRE(eq.mix == doctest::Approx(0.4));
  const auto expected = [&](double hz, double tick) {
    std::complex<double> h = 1.0;
    for (const doc::PaintBand& b : eq.bands)
      h *= dsp::svfResponse(dsp::svfParamsFromInputs(static_cast<float>(b.frequency.at(tick)), static_cast<float>(b.q.at(tick)), static_cast<float>(std::pow(10.0, b.gain.at(tick) / 20.0)),
                                                     static_cast<float>(b.type), static_cast<float>(b.stages), 0.0f, 48000.0),
                            2.0 * std::numbers::pi * hz / 48000.0);
    return 10.0 * std::log10(std::norm(1.0 + 0.4 * (h - 1.0)));
  };
  const EqShape shape(eq, 48000.0);
  REQUIRE(shape.still() != nullptr);
  double worst = 0.0;
  for (uint32_t r = 0; r < kRows; ++r) worst = std::max(worst, std::fabs(10.0 * std::log10(static_cast<double>(shape.still()[r])) - expected(dsp::sourceRowHz(static_cast<float>(r) + 0.5f), 0.0)));
  MESSAGE("a Mix of 40 %: at most " << worst << " dB off");
  CHECK(worst < 0.01);
}

TEST_CASE("VS.34 eqs: the fader of now over the fader it was heard at, with the EQs and without") {
  Told t;
  const auto at = [&](float db, bool mute = false, bool known = true) { return PaintState{1, {t.logged()}, doc::PaintMixer{db, mute, known}}; };
  const auto set = [&](const doc::Command& c) { REQUIRE(t.store.dispatch(c).ok()); };
  const PaintLog plain{at(0.0f)};
  for (const double hz : {300.0, 3000.0}) CHECK(t.change(plain, 1, hz) == doctest::Approx(0.0));
  set(doc::SetTrackVolume{t.track, -6.0f});
  CHECK(t.eqs.moved(*t.store.current(), {}));
  for (const double hz : {50.0, 300.0, 3000.0}) CHECK(t.change(plain, 1, hz) == doctest::Approx(-6.0));
  // Up from what was printed low, and what was printed at both.
  const PaintLog log{at(-30.0f), {2, {t.logged()}, {-6.0f, false, true}}, {3, {}, {0.0f, false, true}}};
  CHECK(t.change(log, 1, 300.0) == doctest::Approx(24.0).epsilon(0.001));
  CHECK(t.change(log, 2, 300.0) == doctest::Approx(0.0));
  CHECK(t.change(log, 3, 300.0) == doctest::Approx(-6.0 - 12.2).epsilon(0.02));  // (heard before there was an EQ)
  CHECK(t.change(log, 3, 50.0) == doctest::Approx(-6.0).epsilon(0.1));
  // An EQ edit at the same time: one times the other.
  t.gain(t.a, -3.0);
  CHECK(t.change(log, 1, 300.0) == doctest::Approx(24.0 + 9.0).epsilon(0.02));
  // Muted: nothing, whatever was printed; and what was printed so is left as it is.
  const PaintLog silent{at(0.0f, true), {2, {t.logged()}, {doc::kMinVolumeDb, false, true}}, {3, {t.logged()}, {}}};
  CHECK(std::fabs(t.change(silent, 1, 3000.0)) < 0.01);
  CHECK(std::fabs(t.change(silent, 2, 3000.0)) < 0.01);
  CHECK(t.change(silent, 3, 3000.0) == doctest::Approx(-6.0).epsilon(0.01));
  set(doc::SetTrackMute{t.track, true});
  for (const uint32_t r : {1u, 2u, 3u}) CHECK(t.change(silent, r, 3000.0) < -100.0);
  CHECK(t.change(log, 1, 3000.0) < -100.0);
  set(doc::SetTrackMute{t.track, false});
  // A lane plays the volume: neither then nor now can be told. Overridden it is the knob.
  auto lane = std::make_shared<doc::AutomationLane>();
  lane->id = t.store.ids().lane();
  lane->param = doc::ParamRef::track(doc::ParamKind::TrackVolume, t.track);
  lane->points = {{0, -20.0f, 0.0f, t.store.ids().breakpoint()}};
  const PaintLog laned{at(0.0f, false, false)};
  CHECK(std::fabs(t.change(laned, 1, 3000.0)) < 0.01);
  set(doc::AddAutomationLane{t.track, lane});
  const PaintLog here{at(0.0f)};  // (with the EQ as it is by now)
  CHECK(std::fabs(t.change(here, 1, 3000.0)) < 0.01);
  const doc::ParamRef by[] = {lane->param};
  CHECK(t.eqs.moved(*t.store.current(), by));
  CHECK(t.change(here, 1, 3000.0, by) == doctest::Approx(-6.0).epsilon(0.01));
}

TEST_CASE("VS.34 eqs: the pan of now over the pan it was heard at, for a cell on the left, in the middle and on the right") {
  Told t;
  const auto at = [&](float pan, doc::PanMode law = doc::PanMode::Balance, bool known = true) { return PaintState{1, {t.logged()}, doc::PaintMixer{0.0f, false, true, pan, law, known}}; };
  const auto set = [&](const doc::Command& c) { REQUIRE(t.store.dispatch(c).ok()); };
  const auto about = [](double db) { return doctest::Approx(db).epsilon(0.001); };
  const auto change = [&](const PaintState& heard, float lies, std::span<const doc::ParamRef> by = {}) { return t.change({heard}, 1, 3000.0, by, 0.0, 0.0, lies); };
  const PaintState middle = at(0.0f);
  CHECK(change(middle, -1.0f) == about(0.0));  // (applied once: before that nothing can have moved)
  set(doc::SetTrackPan{t.track, 0.5f});
  CHECK(t.eqs.moved(*t.store.current(), {}));
  CHECK(change(middle, -1.0f) == about(-6.0206));
  CHECK(change(middle, 0.0f) == about(10.0 * std::log10(0.625)));
  CHECK(change(middle, 1.0f) == doctest::Approx(0.0));
  // Heard to the left, and by another law.
  CHECK(change(at(-0.5f), -1.0f) == about(-6.0206));
  CHECK(change(at(-0.5f), 1.0f) == about(6.0206));
  CHECK(change(at(0.0f, doc::PanMode::ConstantPower), 1.0f) == about(3.0103));
  CHECK(std::fabs(change(at(0.5f), -0.3f)) < 1e-4);
  // With the volume and an EQ edit on top.
  set(doc::SetTrackVolume{t.track, -10.0f});
  t.gain(t.b, -9.0);
  CHECK(change(middle, -1.0f) == doctest::Approx(-19.02).epsilon(0.02));
  set(doc::SetTrackVolume{t.track, 0.0f});
  // What cannot be told stays as it was printed: panned away, True Stereo, a lane.
  const auto stays = [&](const PaintState& heard, std::span<const doc::ParamRef> by = {}) {
    for (const float lies : {-0.9f, 0.0f, 0.9f}) CHECK(std::fabs(change(heard, lies, by)) < 1e-4);
  };
  stays(at(-1.0f));
  stays(at(0.4f, doc::PanMode::Stereo));
  stays(at(0.0f, doc::PanMode::Balance, false));
  set(doc::SetTrackPanMode{t.track, doc::PanMode::Stereo});
  stays(at(0.0f));
  set(doc::SetTrackPanMode{t.track, doc::PanMode::Balance});
  auto lane = std::make_shared<doc::AutomationLane>();
  lane->id = t.store.ids().lane();
  lane->param = doc::ParamRef::track(doc::ParamKind::TrackPan, t.track);
  lane->points = {{0, -0.3f, 0.0f, t.store.ids().breakpoint()}};
  set(doc::AddAutomationLane{t.track, lane});
  const PaintState here = at(0.0f);
  stays(here);
  const doc::ParamRef by[] = {lane->param};
  CHECK(change(here, -1.0f, by) == about(-6.0206));  // (overridden the knob plays)
}

TEST_CASE("VS.34 eqs: the faders of the groups: of those between in the source, of the one looked at and those above it over all; After has its own in it") {
  doc::DocumentStore store;
  const auto run = [&](const doc::ops::EditResult& e) {
    REQUIRE(e.ok());
    REQUIRE(store.dispatch(e->command).ok());
    return e->tracks.at(0);
  };
  const auto track = [&] { return run(doc::ops::createTrack(*store.current(), store.ids(), doc::TrackKind::Audio, {}, "T")); };
  const auto group = [&](std::vector<doc::TrackId> of) { return run(doc::ops::groupTracks(*store.current(), store.ids(), of, "G")); };
  const doc::TrackId a = track(), b = track(), in = group({a}), out = group({in, b});
  const auto set = [&](doc::TrackId t, float db) { REQUIRE(store.dispatch(doc::SetTrackVolume{t, db}).ok()); };
  const auto log = std::make_shared<const PaintLog>(PaintLog{{1, {}}});
  std::vector<VisualizerSource> all(2);
  all[0].track = a, all[1].track = b, all[0].paint = all[1].paint = log;
  const std::array<uint32_t, 2> which{0, 1};
  SourceEqs eqs;
  std::vector<PrintPicture::Source> shown(2);
  const auto apply = [&](doc::TrackId container, bool after = false) {
    eqs.apply(store.current(), [&](doc::TrackId t) { return std::make_shared<const doc::TrackEqs>(doc::trackEqs(*store.current(), t)); }, 48000.0, {}, all, which, container, shown);
    eqs.applyThen(after ? log : nullptr);
  };
  const auto even = [](const doc::SideGains& g) {  // (none of them is panned)
    CHECK(g.lean() == 0.0f);
    return g.flat();
  };
  const auto outside = [&] {
    CHECK(even(eqs.overAll()) == even(eqs.outside() != nullptr ? *eqs.outside()->flat() : doc::SideGains{}));
    CHECK(eqs.panned().one());
    return eqs.overAll().flat();
  };
  apply(out);
  CHECK(eqs.outside() == nullptr);
  CHECK(eqs.together() == nullptr);
  CHECK(shown[0].over.one());
  set(in, -10.0f);
  CHECK(eqs.moved(*store.current(), {}));
  apply(out);
  CHECK_FALSE(eqs.moved(*store.current(), {}));
  CHECK(even(shown[0].over) == doctest::Approx(0.1f).epsilon(0.001));
  CHECK(shown[1].over.one());
  CHECK(eqs.outside() == nullptr);
  set(out, -20.0f);
  CHECK(eqs.moved(*store.current(), {}));
  apply(out);
  CHECK(even(shown[0].over) == doctest::Approx(0.1f).epsilon(0.001));
  CHECK(outside() == doctest::Approx(0.01f).epsilon(0.001));
  CHECK(eqs.together() == eqs.outside());
  // Nothing happened: the same object, and nobody measures again.
  const RowGainPtr was = eqs.together();
  apply(out);
  CHECK(eqs.together() == was);
  // After: that one is in the print; what the group goes into itself is not.
  apply(out, true);
  CHECK(outside() == 1.0f);
  apply(in);
  CHECK(shown[0].over.one());
  CHECK(outside() == doctest::Approx(0.001f).epsilon(0.001));
  apply(in, true);
  CHECK(outside() == doctest::Approx(0.01f).epsilon(0.001));
  // All of the song: each has its own; the master's fader is a listening level.
  set(store.current()->master->id, -30.0f);
  apply(store.current()->master->id);
  CHECK(even(shown[0].over) == doctest::Approx(0.001f).epsilon(0.001));
  CHECK(even(shown[1].over) == doctest::Approx(0.01f).epsilon(0.001));
  CHECK(outside() == 1.0f);
  // Panned: that is not one number for all, so the EQ's gain is without it and each cell gets its own (PrintPicture::Chain::sides).
  REQUIRE(store.dispatch(doc::SetTrackPan{out, 0.5f}).ok());
  apply(out);
  CHECK(eqs.outside() == nullptr);
  CHECK(eqs.together() == nullptr);
  CHECK(eqs.panned() == eqs.overAll());
  CHECK(eqs.panned().left == doctest::Approx(0.0025f).epsilon(0.001));
  CHECK(eqs.panned().right == doctest::Approx(0.01f).epsilon(0.001));
  apply(store.current()->master->id);
  CHECK(eqs.panned().one());
  CHECK(shown[1].over.left == doctest::Approx(0.0025f).epsilon(0.001));
  CHECK(shown[0].over.right == doctest::Approx(0.001f).epsilon(0.001));
}

TEST_CASE("VS.34 picture: what a track's groups are turned down by dims it like its own fader, also where an edit landed, and never raises a sum") {
  PrintStore store;
  fill(store, 0, 0, 256, 1, 1e-4f), fill(store, 1, 0, 256, 1, 1e-4f), fill(store, 2, 0, 256, 1, 2e-4f);
  const PrintPicture::Span span{0.0, 1.0 / static_cast<double>(PrintStore::kColumnTicks), 0.0f, 200.0f};
  const auto even = [](float power) { return doc::SideGains{power, power}; };
  // The heights of one column, its sources turned down so.
  const auto heights = [&](float over0, float over1, const RowGainPtr& now0, uint32_t printedSince, bool summed) {
    std::vector<PrintPicture::Source> two(2);
    two[0].number = 0, two[1].number = 1;
    two[0].colour = {0.75f, 0.15f, 20.0f}, two[1].colour = {0.75f, 0.15f, 200.0f};
    two[0].over = even(over0), two[1].over = even(over1), two[0].now = now0;
    two[0].then = std::make_shared<const PrintedGains>(PrintedGains{{printedSince, nullptr}});
    PrintPicture p;
    p.keepHeights(true);
    if (summed) {
      PrintPicture::Chain c;
      c.sum = 2;
      p.setChain(c);
    }
    p.setSources(two);
    while (p.sync(nullptr, store, span, PrintPicture::Look::All).more) {}
    const uint16_t* h = p.heights(100);
    REQUIRE(h != nullptr);
    return std::vector<uint16_t>(h, h + kRows);
  };
  const auto worst = [](const std::vector<uint16_t>& x, const std::vector<uint16_t>& y) {
    int out = 0;
    for (size_t r = 0; r < x.size(); ++r) out = std::max(out, std::abs(int{x[r]} - int{y[r]}));
    return out;
  };
  constexpr int kNear = 40;  // of 65535
  const std::vector<uint16_t> full = heights(1.0f, 0.0f, nullptr, 1, false), down = heights(0.1f, 0.0f, nullptr, 1, false);
  CHECK(worst(full, down) > 2000);
  CHECK(worst(down, heights(1.0f, 0.0f, gainFlat(even(0.1f)), 1, false)) <= kNear);
  // Printed while an edit landed (older than all that is known): its own fader cannot be told, the group's is over it all the same.
  CHECK(worst(full, heights(1.0f, 0.0f, gainFlat(even(0.1f)), 9, false)) <= kNear);
  CHECK(worst(down, heights(0.1f, 0.0f, gainFlat(even(0.1f)), 9, false)) <= kNear);
  // The sum was printed behind those faders: they say whose it is, not how loud.
  const std::vector<uint16_t> sum = heights(1.0f, 1.0f, nullptr, 1, true);
  CHECK(worst(sum, heights(0.01f, 1.0f, nullptr, 1, true)) <= kNear);
  // What an edit of the quiet one does to the sum is as little as there is of it in there.
  CHECK(worst(sum, heights(0.001f, 1.0f, gainFlat(even(0.01f)), 1, true)) <= 100);
  CHECK(worst(sum, heights(1.0f, 1.0f, gainFlat(even(0.01f)), 1, true)) > 500);
}

TEST_CASE("VS.34 eqs: a fader leaks nothing: what a cut took away is told from the cut alone") {
  const auto deep = [] {
    Told t;
    doc::ops::PaintBandEdit e;
    e.band = t.a, e.q = 0.5, e.gainDb = -24.0;
    (void)t.edit(e);
    e.band = t.line(300.0, -20.0);
    return std::make_shared<const EqShape>(*t.logged(), 48000.0);
  }();
  AlignedBuffer<float> out(kRows), with(kRows);
  GainRatio ratio;
  uint64_t cut = 0, both = 0, fader = 0;
  doc::SideGains sides;
  (void)ratio.over(nullptr, deep.get(), 0.0, 160.0, out.data(), sides, &cut);
  REQUIRE(cut != 0);
  CHECK(sides.one());
  const RowGainPtr low = gainFlat({1e-5f, 1e-5f}), then = gainProduct({deep, low}), up = gainFlat({2.0f, 2.0f});
  // Down by 50 dB then and up now: no row is lost to that, and those that were are the same ones.
  (void)ratio.over(up.get(), low.get(), 0.0, 160.0, with.data(), sides, &fader);
  CHECK(fader == 0);
  CHECK(with[10] == 1.0f);
  CHECK(sides.flat() == doctest::Approx(2e5f));
  CHECK(sides.lean() == 0.0f);
  (void)ratio.over(up.get(), then.get(), 0.0, 160.0, with.data(), sides, &both);
  CHECK(both == cut);
  CHECK(sides.flat() == doctest::Approx(2e5f));
  for (uint32_t r = 0; r < kRows; ++r) REQUIRE(with[r] == out[r]);
  // Turned down to nothing there is nothing to be lost.
  const RowGainPtr nothing = gainFlat({0.0f, 0.0f});
  (void)ratio.over(nothing.get(), then.get(), 0.0, 160.0, with.data(), sides, &both);
  CHECK(both == 0);
  CHECK(sides == doc::SideGains{0.0f, 0.0f});
  // Panned: two numbers, and what the one side had none of is the other's.
  const RowGainPtr right = gainFlat({0.5f, 2.0f}), hard = gainFlat({0.0f, 2.0f});
  (void)ratio.over(right.get(), low.get(), 0.0, 160.0, with.data(), sides, &both);
  CHECK(sides.lean() == doctest::Approx(0.6f));
  (void)ratio.over(right.get(), hard.get(), 0.0, 160.0, with.data(), sides, &both);
  CHECK(sides.one());
  CHECK(gainFlat({}) == nullptr);
  CHECK(ratio.still(up.get(), then.get()));
  CHECK_FALSE(differs(up.get(), low.get()).empty());
  CHECK(differs(low.get(), low.get()).empty());
}

TEST_CASE("VS.4b eqs: rows that were cut away hold nothing the picture could be made of") {
  Told t;
  doc::ops::PaintBandEdit deep;
  deep.band = t.a, deep.q = 0.5, deep.gainDb = -24.0;
  (void)t.edit(deep);
  const doc::DeviceId more = t.line(300.0, -20.0);
  const auto was = std::make_shared<const EqShape>(*t.logged(), 48000.0);
  doc::ops::PaintBandEdit gone;
  gone.band = more, gone.remove = true;
  (void)t.edit(gone);
  const auto half = std::make_shared<const EqShape>(*t.logged(), 48000.0);
  AlignedBuffer<float> out(kRows);
  GainRatio ratio;
  uint64_t lost = 0;
  doc::SideGains sides;
  (void)ratio.over(nullptr, was.get(), 0.0, 160.0, out.data(), sides, &lost);
  const auto group = [](float hz) { return static_cast<uint32_t>(dsp::sourceRowOf(hz)) / 8; };
  CHECK((lost >> group(300.0f) & 1u) == 1u);
  CHECK((lost >> group(3000.0f) & 1u) == 0u);
  for (uint32_t g = 0; g < kRowGroups; ++g) {
    uint32_t deepRows = 0;
    for (uint32_t r = 8 * g; r < 8 * g + 8; ++r) deepRows += was->still()[r] < 0.001f ? 1 : 0;
    CHECK((lost >> g & 1u) == (deepRows >= 4 ? 1u : 0u));
  }
  (void)ratio.over(half.get(), half.get(), 0.0, 160.0, out.data(), sides, &lost);  // (still cut: as it was heard)
  CHECK(lost == 0);
  // In the picture they have the colour of what is from before the last edit, the rest has not.
  PrintStore store;
  fill(store, 0, 0, 256, 1, 1e-5f);
  std::vector<PrintPicture::Source> one(1);
  one[0].colour = {0.75f, 0.15f, 20.0f};
  one[0].then = std::make_shared<const PrintedGains>(PrintedGains{{1, was}});
  PrintPicture p;
  p.setSources(one);
  const PrintPicture::Span span{0.0, 1.0 / static_cast<double>(PrintStore::kColumnTicks), 0.0f, 200.0f};
  CHECK(p.sync(nullptr, store, span, PrintPicture::Look::All).any());
  bool outdated = false;
  p.outdated(span, [&](double, double) { outdated = true; });
  CHECK_FALSE(outdated);
}

TEST_CASE("VS.12 picture: what an undo makes right again loses the line of the outdated where it is silent, too, and gets it back") {
  constexpr int64_t kSilent = 100, kColumns = 200;
  constexpr auto kColumn = static_cast<double>(PrintStore::kColumnTicks);
  PrintStore store;
  store.write(0, 0.0, static_cast<double>(kSilent) * kColumn, 2, dsp::SourceColumn{});
  fill(store, 0, kSilent, kColumns, 2, 1e-5f);
  fill(store, 1, 0, kColumns, 1, 1e-5f);  // (another one sounds all the time: a column is not one source's alone)
  std::vector<PrintPicture::Source> two(2);
  two[0].number = 0, two[0].colour = {0.75f, 0.15f, 20.0f}, two[0].revision = 2;
  two[1].number = 1, two[1].colour = {0.7f, 0.12f, 250.0f}, two[1].revision = 1;
  PrintPicture p;
  const PrintPicture::Span span{0.0, 1.0 / kColumn, 0.0f, static_cast<float>(kColumns)};
  const auto marked = [&](uint32_t revision, std::shared_ptr<const StillRights> still) {  // columns with the line, from the first on
    two[0].revision = revision, two[0].still = std::move(still);
    p.setSources(two);
    (void)p.sync(nullptr, store, span, PrintPicture::Look::All);
    std::pair<double, double> out{0.0, 0.0};
    p.outdated(span, [&](double a, double b) { out.first += (b - a) / kColumn, out.second = b / kColumn; });
    return out;
  };
  const auto right = [](double from, double to) { return std::make_shared<const StillRights>(StillRights{{2, 3, from, to}}); };
  CHECK(marked(2, nullptr).first == 0.0);
  CHECK(marked(3, nullptr).first == doctest::Approx(200.0));  // an edit
  CHECK(marked(2, nullptr).first == 0.0);                      // undone by going back to its revision (a fader, a mute)
  CHECK(marked(3, nullptr).first == doctest::Approx(200.0));
  CHECK(marked(4, right(0.0, 0.0)).first == 0.0);              // undone
  // The same revision, and less of it is right: in the silence, and in the sound.
  CHECK(marked(4, right(0.0, 64.0 * kColumn)) == std::pair{64.0, 64.0});
  CHECK(marked(4, right(120.0 * kColumn, 130.0 * kColumn)) == std::pair{10.0, 130.0});
  CHECK(marked(4, right(0.0, 0.0)).first == 0.0);
  // Another source's edit says nothing about it: only that one's print is outdated then.
  two[1].revision = 2;
  CHECK(marked(4, right(0.0, 0.0)).first == doctest::Approx(200.0));
  two[1].still = std::make_shared<const StillRights>(StillRights{{1, 2, 0.0, 0.0}});
  CHECK(marked(4, right(0.0, 0.0)).first == 0.0);
  // The sum's print: the same.
  store.write(7, 0.0, static_cast<double>(kSilent) * kColumn, 2, dsp::SourceColumn{});
  fill(store, 7, kSilent, kColumns, 2, 1e-5f);
  PrintPicture::Chain sum;
  sum.sum = 7;
  for (const uint32_t revision : {2u, 3u, 2u}) {
    CAPTURE(revision);
    sum.revision = revision;
    p.setChain(sum);
    CHECK(marked(4, right(0.0, 0.0)).first == doctest::Approx(revision == 3 ? 200.0 : 0.0));
  }
}

// ---- the whole mix -----------------------------------------------------------------------------------------------------------------

TEST_CASE("VS.4b picture: an EQ over all of them is the same as on each of them, and only lights the columns again") {
  constexpr uint32_t kSources = 5;
  constexpr int64_t kColumns = 640;
  PrintStore store;
  std::vector<PrintPicture::Source> shown(kSources);
  for (uint32_t i = 0; i < kSources; ++i) {
    vtest::print(store, i, 1, std::array{"Bass", "Pad", "Keys", "Lead", "Hats"}[i], 0.0, static_cast<double>(kColumns) / 48.0);
    shown[i].number = i, shown[i].colour = Oklch{0.72f, 0.13f, 70.0f * static_cast<float>(i)};
  }
  Told t;
  const auto eq = std::make_shared<const EqShape>(*t.logged(), 48000.0);
  const PrintPicture::Span span{0.0, 1.0 / static_cast<double>(PrintStore::kColumnTicks), 0.0f, static_cast<float>(kColumns)};
  PrintPicture together;
  together.setSources(shown);
  together.setAll(std::make_shared<const Plain>(1.0f));
  (void)together.sync(nullptr, store, span, PrintPicture::Look::All);
  const uint64_t composed = together.stats().columns, lit = together.stats().lit;
  together.setAll(eq);
  while (together.sync(nullptr, store, span, PrintPicture::Look::All).more) {}
  CHECK(together.stats().columns == composed);
  CHECK(together.stats().lit - lit >= static_cast<uint64_t>(kColumns) - 1);
  // The same in texels: composed with the EQ on each source, against mixed and lit with it.
  std::vector<PrintLayer> layers;
  std::array<uint32_t, kRows> each{}, all{};
  AlignedBuffer<uint16_t> levels(kRows);
  AlignedBuffer<uint32_t> colours(kRows);
  AlignedBuffer<float> tint(kSources * 4 * size_t{kRowGroups}), one(kRows);
  std::fill_n(one.data(), kRows, 1.0f);
  for (uint32_t i = 0; i < kSources; ++i)
    for (uint32_t g = 0; g < kRowGroups; ++g) {
      const Rgbf c = rgbOf(rampAt(shown[i].colour, (static_cast<float>(g) + 0.5f) / static_cast<float>(kRowGroups)));
      float* to = tint.data() + 4 * (size_t{i} * kRowGroups + g);
      to[0] = 255.0f * c.r, to[1] = 255.0f * c.g, to[2] = 255.0f * c.b, to[3] = 0.0f;
    }
  int worst = 0;
  double sum = 0.0, cells = 0.0;
  const PrintStore::View view = store.view(false);
  for (int64_t c = 0; c < kColumns; c += 7) {
    layers.clear();
    for (uint32_t i = 0; i < kSources; ++i)
      view.blocks(i, c, c + 1, 0, [&](const PrintStore::Block& b) {
        if (b.cells) layers.push_back({b.levels + static_cast<size_t>(c - b.column) * kRows, eq->still(), tint.data() + size_t{i} * 4 * kRowGroups, -30, 1});
      });
    if (layers.empty()) continue;
    (void)composeColumn(layers.data(), static_cast<uint32_t>(layers.size()), each.data());
    for (PrintLayer& l : layers) l.gain = one.data(), l.gainLo = l.gainHi = 0;
    (void)mixColumn(layers.data(), static_cast<uint32_t>(layers.size()), levels.data(), colours.data());
    lightColumn(levels.data(), colours.data(), eq->still(), all.data());
    for (uint32_t r = 0; r < kRows; ++r)
      for (const uint32_t shift : {0u, 8u, 16u}) {
        const int off = std::abs(static_cast<int>(each[r] >> shift & 255u) - static_cast<int>(all[r] >> shift & 255u));
        worst = std::max(worst, off), sum += off, cells += 1.0;
      }
  }
  MESSAGE("an EQ on all against on each: at most " << worst << " of 255 off, " << sum / cells << " in the mean");
  CHECK(worst <= 4);
  CHECK(sum / cells < 0.5);
}

// ---- the window --------------------------------------------------------------------------------------------------------------------

namespace {

// Drums (Kick, Snare), Bass and Pad, printed for 16 beats, all shown.
struct Mix : vtest::Stage {
  doc::TrackId drums, kick, snare, bass, pad;
  VisualizerWindow* w = nullptr;
  explicit Mix(float wide = 1000.0f, bool open = true) : vtest::Stage(1100, 600) {
    drums = track("Drums", 0xEF7B7B, doc::TrackKind::Group);
    kick = track("Kick", 0xEF7B7B, doc::TrackKind::Audio, drums), snare = track("Snare", 0xF0A35E, doc::TrackKind::Audio, drums);
    bass = track("Bass", 0x4BB416, doc::TrackKind::Audio), pad = track("Pad", 0x8499F0, doc::TrackKind::Audio);
    for (VisualizerSource& s : port.list) {
      s.paint = std::make_shared<const PaintLog>(PaintLog{{1, {}}});
      vtest::print(port.store, s.source, 1, s.name, 0.0, 16.0);
    }
    if (!open) return;
    w = &this->open({0.0f, 0.0f, wide, 420.0f});
    ready();
  }
  void ready() {
    w = findVisualizer(*from);
    REQUIRE(w != nullptr);
    d.tree().layoutNow();
    w->print().setTimeView(0.0, w->print().plotRect().w / (16.0 * kBeat));
    d.advance(0.1);
  }
  void tool(const char* name) {
    Widget* c = w->tools().find(name);
    REQUIRE(c != nullptr);
    d.click(vtest::centre(c->rect()));
  }
  void name(const char* n, bool open = false) {
    for (size_t i = 0; i < w->legend().items().size(); ++i)
      if (w->legend().items()[i].name == n) {
        const Vec2 at = vtest::centre(w->legend().itemRect(i));
        open ? d.doubleClick(at) : d.click(at);
        return;
      }
    FAIL("no name " << n);
  }
  Vec2 at(double hz) { return {vtest::centre(w->print().plotRect()).x, w->print().yOfRow(dsp::sourceRowOf(static_cast<float>(hz)))}; }
  std::string chip() { return w->tools().eq().visible() ? w->tools().eq().text().track + ": " + w->tools().eq().text().name : std::string(); }
  std::vector<doc::PaintEq> eqs(doc::TrackId t) const { return doc::paintEqs(*ctx.doc(), t); }
  doc::TrackId master() const { return ctx.doc()->master->id; }
  Menu& menu() {
    d.click(vtest::centre(w->tools().eq().rect()));
    auto* m = dynamic_cast<Menu*>(layer->top());
    REQUIRE(m != nullptr);
    return *m;
  }
  void choose(const std::string& label) {
    Menu& m = menu();
    for (int32_t i = 0; i < static_cast<int32_t>(m.items().size()); ++i)
      if (m.items()[static_cast<size_t>(i)].label == label) {
        d.click(vtest::centre(m.itemRect(i)));
        return;
      }
    FAIL("no item " << label);
  }
};

}  // namespace

TEST_CASE("VS.4b window: you draw on what is shown: a track's EQ, a group's, the master's") {
  Mix s;
  CHECK(s.chip() == "Master: new EQ");
  s.tool("eq-line");
  s.d.click(s.at(1000.0));
  REQUIRE(s.eqs(s.master()).size() == 1);
  CHECK(s.eqs(s.master())[0].bands.size() == 1);
  CHECK(s.chip() == "Master: EQ");
  s.name("Bass");
  CHECK(s.w->tools().mode() == PlotMode::EqLine);
  CHECK(s.chip() == "Bass: new EQ");
  s.d.click(s.at(200.0));
  REQUIRE(s.eqs(s.bass).size() == 1);
  CHECK(s.chip() == "Bass: EQ");
  s.name("Bass");  // all of them again: the master's EQ, its line still there to be taken
  CHECK(s.chip() == "Master: EQ");
  CHECK(s.w->tools().mode() == PlotMode::Find);
  s.tool("eq-line");
  s.d.drag(s.at(1000.0), s.at(3000.0));
  CHECK(s.eqs(s.master())[0].bands.size() == 1);
  CHECK(s.eqs(s.master())[0].bands[0].frequency.at(0.0) == doctest::Approx(3000.0).epsilon(0.05));
  // The members of a group: the group's.
  s.name("Drums", true);
  REQUIRE(s.w->drawn().size() == 2);
  CHECK(s.chip() == "Drums: new EQ");
  s.d.click(s.at(500.0));
  CHECK(s.eqs(s.drums).size() == 1);
  CHECK(s.eqs(s.kick).empty());
  // Two that are no whole group: off, and why.
  REQUIRE(s.ctx.store().dispatch(doc::SetTrackSolo{s.kick, true}).ok());
  REQUIRE(s.ctx.store().dispatch(doc::SetTrackSolo{s.bass, true}).ok());
  CHECK(s.w->tools().mode() == PlotMode::Find);
  Widget* line = s.w->tools().find("eq-line");
  CHECK_FALSE(line->enabled());
  CHECK(std::string(line->info().body).find("no chain of their own") != std::string::npos);
  CHECK(s.chip().empty());
  // The soloed one alone is itself.
  REQUIRE(s.ctx.store().dispatch(doc::SetTrackSolo{s.bass, false}).ok());
  CHECK(line->enabled());
  CHECK(s.chip() == "Kick: new EQ");
}

TEST_CASE("visualizer lines: before the click the line is seen as it will be, and the box says how much of whose sound it takes") {
  Mix s;
  const auto picture = [&] { return s.picture(); };
  const auto last = [&] { return s.w->print().pointerLines().empty() ? std::string() : s.w->print().pointerLines().back().text; };
  const auto changed = [&](const Image& a, const Image& b, double hz) {  // how much, in the row of `hz`, right of the pointer's box
    const Vec2 p = s.at(hz);
    const int32_t x = s.w->print().plotRect().right() - 12;
    int most = 0;
    for (int k = 0; k < 3; ++k) most = std::max(most, std::abs(a.pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(p.y))[k] - b.pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(p.y))[k]));
    return most;
  };
  const Image before = picture();
  s.tool("eq-line");
  CHECK(s.w->tools().settings().strength == 6.0);
  s.d.leave();
  const Image without = picture();
  (void)s.d.move(s.at(1000.0));
  REQUIRE(s.w->lines().ghost().has_value());
  CHECK(*s.w->lines().ghost() == doctest::Approx(1000.0).epsilon(0.02));
  CHECK(last() == "Click: \xE2\x88\x92" "6 dB on Master");
  const Image with = picture();
  CHECK(changed(without, with, 1000.0) > 60);  // its middle
  CHECK(changed(without, with, 1100.0) > 2);   // its colour
  CHECK(changed(without, with, 5000.0) == 0);
  s.d.leave();
  CHECK_FALSE(s.w->lines().ghost().has_value());
  CHECK(changed(without, picture(), 1000.0) == 0);  // (nothing of it is left behind)
  // Whose, which way, and that a dynamic one is no more than that.
  s.d.click(vtest::centre(s.w->tools().find("boost")->rect()));
  s.name("Bass");
  (void)s.d.move(s.at(500.0));
  CHECK(last() == "Click: +6 dB on Bass");
  s.d.click(vtest::centre(s.w->tools().find("dynamic")->rect()));
  (void)s.d.move(s.at(500.0));
  CHECK(last() == "Click: up to +6 dB on Bass");
  s.d.click(vtest::centre(s.w->tools().find("static")->rect()));
  // The click does it; over a line there is nothing to be said, a click would take that.
  s.d.click(s.at(500.0));
  REQUIRE(s.eqs(s.bass).size() == 1);
  CHECK(s.eqs(s.bass)[0].bands[0].gain.at(0.0) == doctest::Approx(6.0));
  CHECK(s.eqs(s.bass)[0].bands[0].frequency.at(0.0) == doctest::Approx(500.0).epsilon(0.02));
  (void)s.d.move(s.at(500.0));
  CHECK_FALSE(s.w->lines().ghost().has_value());
  CHECK_FALSE(last().starts_with("Click"));
  // Find says nothing of the kind.
  s.tool("find");
  (void)s.d.move(s.at(2000.0));
  CHECK_FALSE(last().starts_with("Click"));
}

TEST_CASE("VS.4b window: the EQ that is there is used; the menu has the others, and a new one") {
  Mix s;
  s.name("Pad");
  const doc::DeviceId first = test_blocks::addModule(s.ctx.store(), s.pad, "eq");
  const doc::DeviceId squeeze = test_blocks::addModule(s.ctx.store(), s.pad, "compressor");
  CHECK(s.chip() == "Pad: new EQ");  // (that one is not at the end)
  s.choose("EQ");
  CHECK(s.w->target().eq == first);
  CHECK(s.chip() == "Pad: EQ");
  CHECK(s.w->tools().mode() == PlotMode::EqLine);
  CHECK(s.w->tools().eq().text().estimate);
  CHECK(s.w->tools().eq().text().info.find("estimate until it is played") != std::string::npos);
  s.d.click(s.at(1000.0));
  CHECK(s.eqs(s.pad).size() == 1);
  // A new one: made with the first line, also after that one was thought better of.
  s.choose("New EQ at the end");
  CHECK(s.chip() == "Pad: new EQ");
  CHECK(s.eqs(s.pad).size() == 1);
  s.d.down(s.at(400.0));
  CHECK(s.eqs(s.pad).size() == 2);
  s.d.press("Escape");
  s.d.up(s.at(400.0));
  CHECK(s.eqs(s.pad).size() == 1);
  s.d.click(s.at(400.0));
  REQUIRE(s.eqs(s.pad).size() == 2);
  const doc::DeviceId made = s.w->target().eq;
  CHECK(made != first);
  CHECK(doc::mainPath(*s.ctx.doc(), *doc::findTrackPtr(*s.ctx.doc(), s.pad)).blocks.back()->id == made);
  CHECK_FALSE(s.w->tools().eq().text().estimate);
  // It stays the one that is drawn on while its track is looked at, whatever comes after it.
  (void)test_blocks::addModule(s.ctx.store(), s.pad, "eq");
  CHECK(s.w->target().eq == made);
  s.name("Pad"), s.name("Pad");
  CHECK(s.w->target().eq == made);
  // Switched off: said, and switched on again in the menu.
  REQUIRE(s.ctx.store().dispatch(doc::SetDeviceActive{made, false}).ok());
  CHECK(s.chip() == "Pad: EQ (off)");
  s.choose("Switch On");
  CHECK(s.chip() == "Pad: EQ");
  // One in M/S is listed, not to be had.
  REQUIRE(s.ctx.store().dispatch(doc::ops::setEqMode(*s.ctx.doc(), s.ctx.store().ids(), first, doc::EqMode::MidSide)->command).ok());
  Menu& m = s.menu();
  REQUIRE(m.items().size() == 5);
  CHECK_FALSE(m.items()[0].enabled);
  CHECK(m.items()[0].info.find("Stereo") != std::string::npos);
  CHECK(m.items()[0].shortcut == "before Compressor");
  CHECK(m.items()[1].checked);
  s.d.press("Escape");
  CHECK(visualizerOpen(*s.from));
  (void)squeeze;
}

TEST_CASE("VS.4b window: on the master a line goes before the limiter, and the strip says what that means") {
  Mix s;
  const doc::DeviceId limiter = test_blocks::addModule(s.ctx.store(), s.master(), "limiter");
  s.tool("eq-line");
  s.d.click(s.at(1000.0));
  const doc::MainPath path = doc::mainPath(*s.ctx.doc(), *s.ctx.doc()->master);
  REQUIRE(path.blocks.size() == 2);
  CHECK(path.blocks[1]->id == limiter);
  CHECK(path.blocks[0]->id == s.w->target().eq);
  CHECK(s.w->tools().eq().text().estimate);
  CHECK(s.w->tools().eq().text().info.find("before Limiter") != std::string::npos);
  CHECK(s.w->tools().eq().text().info.find("not in the picture") != std::string::npos);
}

TEST_CASE("VS.4b window: EQ Line, from the menu of the EQ button of the highlight's card, shows that track alone, to be drawn on; the highlight stays") {
  Mix s;
  const auto place = [&](double beat, double hz) { return Vec2{s.w->print().xOfTick(beat * kBeat), s.at(hz).y}; };
  s.d.drag(place(1.0, 60.0), place(6.0, 2000.0), 6, mod::kShift);
  s.d.advance(0.3);
  HighlightReadout& r = s.w->readout();
  REQUIRE_FALSE(r.rows().empty());
  size_t row = 0;
  while (row < r.rows().size() && r.rows()[row].name != "Bass") ++row;
  REQUIRE(row < r.rows().size());
  s.d.move(vtest::centre(r.eqRect(row)));
  CHECK(std::string(r.info().title) == "EQ");
  s.d.click(vtest::centre(r.eqRect(row)));
  auto* menu = dynamic_cast<Menu*>(s.layer->top());
  REQUIRE(menu != nullptr);
  for (int32_t i = 0; i < static_cast<int32_t>(menu->items().size()); ++i)
    if (menu->items()[static_cast<size_t>(i)].label == "EQ Line on Bass") {
      s.d.click(vtest::centre(menu->itemRect(i)));
      break;
    }
  REQUIRE(s.w->drawn().size() == 1);
  CHECK(s.port.list[s.w->drawn()[0]].name == "Bass");
  CHECK(s.w->tools().mode() == PlotMode::EqLine);
  CHECK(s.chip() == "Bass: new EQ");
  CHECK(r.tool(HighlightReadout::On::Song).has());
  CHECK_FALSE(r.rows().empty());
  // The master's EQ counts in the numbers, as in the picture: what it takes away is taken from all of them.
  const double before = r.shares().power;
  s.name("Bass");
  s.tool("eq-line");
  s.d.click(place(14.0, 300.0));  // (beside the card)
  REQUIRE(s.eqs(s.master()).size() == 1);
  s.d.advance(0.3);
  CHECK(r.shares().power < before);
}

TEST_CASE("VS.4b window: Esc lets go of the selected line, then of the tool, and leaves what is shown alone") {
  Mix s;
  s.name("Bass");
  s.tool("eq-line");
  s.d.click(s.at(1000.0));
  CHECK(s.w->lines().selected().valid());
  s.d.press("Escape");
  CHECK_FALSE(s.w->lines().selected().valid());
  CHECK(s.w->tools().mode() == PlotMode::EqLine);
  CHECK(s.w->drawn().size() == 1);
  s.d.press("Escape");
  CHECK(s.w->tools().mode() == PlotMode::Find);
  CHECK(s.w->drawn().size() == 1);
  CHECK(s.eqs(s.bass)[0].bands.size() == 1);
  s.d.press("Escape");
  CHECK(s.w->drawn().size() == 3);
  CHECK(visualizerOpen(*s.from));
}

TEST_CASE("VS.4b window: opened from an EQ it shows its track and draws on that EQ") {
  Mix s(1000.0f, false);
  const doc::DeviceId mid = test_blocks::addModule(s.ctx.store(), s.snare, "eq");
  (void)test_blocks::addModule(s.ctx.store(), s.snare, "eq");
  openVisualizer(*s.from, s.ctx, s.snare, mid);
  s.ready();
  REQUIRE(s.w->drawn().size() == 1);
  CHECK(s.port.list[s.w->drawn()[0]].name == "Snare");  // (in a group that was not opened)
  CHECK(s.w->tools().mode() == PlotMode::EqLine);
  CHECK(s.w->target().eq == mid);
  CHECK_FALSE(s.w->tools().eq().text().estimate);
  // Open already, from the master's: everything, whatever is soloed; the legend has the way back.
  const doc::DeviceId top = test_blocks::addModule(s.ctx.store(), s.master(), "eq");
  REQUIRE(s.ctx.store().dispatch(doc::SetTrackSolo{s.bass, true}).ok());
  CHECK(s.w->drawn().size() == 1);
  s.w->setShown(VisualizerWindow::View::Spectrogram, false);
  openVisualizer(*s.from, s.ctx, s.master(), top);
  CHECK(findVisualizer(*s.from) == s.w);
  CHECK(s.w->shown(VisualizerWindow::View::Spectrogram));
  CHECK(s.w->drawn().size() == 3);
  CHECK(s.w->target().eq == top);
  s.d.tree().layoutNow();
  s.d.click(vtest::centre(s.w->back().backRect()));
  CHECK(s.w->drawn().size() == 1);
  // A port that lists the track only later.
  std::vector<VisualizerSource> all = std::exchange(s.port.list, {});
  s.port.changed();
  openVisualizer(*s.from, s.ctx, s.pad);
  s.port.list = std::move(all);
  s.port.changed();
  REQUIRE(s.w->drawn().size() == 1);
  CHECK(s.port.list[s.w->drawn()[0]].name == "Pad");
}

TEST_CASE("VS.4b window: opened from the master's EQ with a single track there is, it is the master's") {
  Lines s;
  const doc::DeviceId top = test_blocks::addModule(s.ctx.store(), s.ctx.doc()->master->id, "eq");
  CHECK(s.w->target().track == s.a);
  s.w->drawOn(s.ctx.doc()->master->id, top);
  CHECK(s.w->target().eq == top);
  s.d.click(Lines::centre(s.w->legend().itemRect(0)));
  CHECK(s.w->target().track == s.a);
}

TEST_CASE("VS.4b strip: everything is to be had in the narrowest window, whatever is offered") {
  Mix s(VisualizerWindow::kMinW);
  ToolStrip& strip = s.w->tools();
  strip.setOffered(PlotMode::EqBrush, true);
  strip.setDynamicOffered(true);
  for (const float wide : {VisualizerWindow::kMinW, 531.0f, 640.0f, 760.0f, 1000.0f})
    for (const PlotMode m : {PlotMode::Find, PlotMode::EqLine, PlotMode::EqBrush}) {
      CAPTURE(wide);
      CAPTURE(static_cast<int>(m));
      FloatingWindow::Geometry g = s.w->geometry();
      g.w = wide;
      s.w->setGeometry(g);
      strip.setMode(m);
      s.d.tree().layoutNow();
      std::vector<const char*> there{"find", "eq-line", "eq-brush", "eq"};
      if (m != PlotMode::Find) there.insert(there.end(), {"static", "dynamic", "shape", "cut", "boost"});
      if (m == PlotMode::EqLine) there.push_back("width");
      if (m == PlotMode::EqBrush) there.insert(there.end(), {"size", "softness"});
      for (const char* n : there) {
        CAPTURE(n);
        const IRect r = strip.find(n)->rect();
        CHECK(r.w >= 24);
        CHECK(r.h > 0);
        CHECK(r.right() <= strip.rect().right());
        CHECK(r.bottom() <= strip.rect().bottom());
      }
      const char* strength = m == PlotMode::EqBrush ? "strength-pass" : "strength";  // (VS.16: the brush's is a pass's)
      if (m != PlotMode::Find) CHECK((strip.find(strength)->rect().w > 40 || strip.find("strength-box")->rect().w > 40));
      CHECK(strip.rect().bottom() <= s.w->print().rect().y);
    }
}

TEST_CASE("VS.4b strip: strength and width are there again the next time, the tool is not") {
  Mix s;
  s.name("Bass");
  s.tool("eq-line");
  auto* width = dynamic_cast<DragBox*>(s.w->tools().find("width"));
  REQUIRE(width != nullptr);
  s.d.wheel(vtest::centre(width->rect()), 10.0f);
  s.d.advance(1.0);
  const double wide = s.w->tools().settings().width;
  CHECK(wide > 0.5);
  toggleVisualizer(*s.from, s.ctx);
  s.d.advance(0.1);
  toggleVisualizer(*s.from, s.ctx);
  s.ready();
  CHECK(s.w->tools().mode() == PlotMode::Find);
  CHECK(s.w->tools().settings().width == doctest::Approx(wide).epsilon(0.001));
}

TEST_CASE("visualizer eq goldens") {
  const auto check = [](const std::string& name, const Image& img) {
    auto ref = readPng(std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + name + ".png");
    if (!ref.ok()) {
      REQUIRE(writePng(name + ".actual.png", img).ok());
      FAIL_CHECK("no golden " << name << ": wrote " << name << ".actual.png");
      return;
    }
    CHECK(ui::test::matchesGolden(name, img, *ref));
  };
  for (const bool brush : {false, true}) {
    vtest::Stage s(900, 420);
    REQUIRE(s.d.enableGpu().ok());
    s.song();
    VisualizerWindow& w = s.open({0, 0, 900, 420});
    s.bars(w, 8, 16);
    const auto press = [&](const char* name) {
      Widget* c = w.tools().find(name);
      REQUIRE(c != nullptr);
      s.d.click(vtest::centre(c->rect()));
    };
    const auto at = [&](double beat, double hz) { return Vec2{w.print().xOfTick(beat * kBeat), w.print().yOfRow(dsp::sourceRowOf(static_cast<float>(hz)))}; };
    const doc::TrackId master = s.ctx.doc()->master->id;  // everything is shown: its EQ
    if (!brush) {  // a cut and a boost; the boost is selected, the cut pointed at
      press("eq-line");
      s.d.click(at(48.0, 3000.0));
      press("boost");
      s.d.click(at(48.0, 250.0));
      s.d.move(at(48.0, 3000.0));
      s.d.advance(1.0);
      REQUIRE(doc::paintEq(*s.ctx.doc(), master)->bands.size() == 2);
      check("visualizer-eq-lines", s.picture());
      continue;
    }
    // Two strokes that are there, a cut that rises and a boost along the bass; a third one under the hand.
    press("eq-brush");
    PaintSettings p = w.tools().settings();
    p.strength = 18.0, p.size = 26.0, p.softness = 0.5, p.boost = false;
    w.tools().setSettings(p);
    s.d.drag(at(38.0, 500.0), at(46.0, 4000.0), 12);
    p.strength = 12.0, p.boost = true;
    w.tools().setSettings(p);
    s.d.drag(at(33.0, 90.0), at(41.0, 90.0), 12);
    s.d.advance(1.0);
    REQUIRE(w.brush().waiting() == 0);
    REQUIRE(doc::paintedStrokes(*doc::paintEq(*s.ctx.doc(), master)).size() == 2);
    p.strength = 18.0, p.boost = false;
    w.tools().setSettings(p);
    s.d.down(at(58.0, 1500.0));
    for (int i = 1; i <= 12; ++i) s.d.move(at(58.0 + 4.0 * i / 12.0, 1500.0 + 1500.0 * i / 12.0));
    s.d.advance(0.2);
    check("visualizer-eq-brush", s.picture());
    s.d.press("Escape");
    s.d.up(at(62.0, 3000.0));
  }
}

TEST_CASE("VS.4b costs: a drag of an EQ over 16 sources" * doctest::test_suite("perf")) {
  constexpr uint32_t kSources = 16;
  constexpr int64_t kColumns = 1800;
  PrintStore store;
  std::vector<PrintPicture::Source> shown(kSources);
  static constexpr const char* kNames[8] = {"Kick", "Hats", "Bass", "Pad", "Keys", "Lead", "Vocal", "Snare"};
  for (uint32_t i = 0; i < kSources; ++i) {
    vtest::print(store, i, 1, kNames[i % 8], 0.0, 64.0 * static_cast<double>(kColumns) / 48.0 / 64.0 * 16.0);
    shown[i].number = i, shown[i].colour = Oklch{0.72f, 0.13f, 22.0f * static_cast<float>(i)};
  }
  Told t;
  const auto eq = [&](double db) {
    t.gain(t.a, db);
    return std::make_shared<const EqShape>(*t.logged(), 48000.0);
  };
  const auto ms = [](auto&& f) {
    double best = 1e9;
    for (int i = 0; i < 12; ++i) {
      const auto a = std::chrono::steady_clock::now();
      f(i);
      best = std::min(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count());
    }
    return best;
  };
  for (const int level : {0, 2}) {
    CAPTURE(level);
    const PrintPicture::Span span{0.0, 1.0 / static_cast<double>(PrintStore::kColumnTicks * PrintStore::span(static_cast<uint32_t>(level))), 0.0f, static_cast<float>(level == 0 ? kColumns : kColumns / 2)};
    const auto whole = [&](PrintPicture& p) {
      while (p.sync(nullptr, store, span, PrintPicture::Look::All).more) {}
    };
    PrintPicture p;
    std::vector<PrintPicture::Source> now = shown;
    const double plain = ms([&](int) {
      PrintPicture q;
      q.setSources(shown);
      whole(q);
    });
    p.setSources(shown);
    p.setAll(eq(-1.0));
    whole(p);
    const double together = ms([&](int i) {
      p.setAll(eq(-2.0 - i));
      whole(p);
    });
    p.setAll(nullptr);
    whole(p);
    const double one = ms([&](int i) {
      now[3].now = eq(-2.5 - i);
      p.setSources(now);
      whole(p);
    });
    const double all = ms([&](int i) {
      const auto e = eq(-3.0 - i);
      for (PrintPicture::Source& s : now) s.now = e;
      p.setSources(now);
      whole(p);
    });
    // Every coarse column holds an edit: parts of two EQs each.
    double parts = 0.0;
    if (level > 0) {
      for (uint32_t i = 0; i < kSources; ++i)
        for (int64_t c = 0; c < kColumns * 8; c += 16) {
          dsp::SourceColumn x;
          x.silent = false;
          x.power.fill(1e-5f);
          store.write(i, static_cast<double>(c * PrintStore::kColumnTicks), static_cast<double>((c + 7) * PrintStore::kColumnTicks), 2, x);
        }
      for (uint32_t i = 0; i < kSources; ++i) store.flush(i);
      const auto was = std::make_shared<const PrintedGains>(PrintedGains{{1, nullptr}, {2, eq(-20.0)}});
      for (PrintPicture::Source& s : now) s.then = was;
      parts = ms([&](int i) {
        const auto e = eq(-4.0 - i);
        for (PrintPicture::Source& s : now) s.now = e;
        p.setSources(now);
        whole(p);
      });
    }
    MESSAGE("level " << level << ", " << span.x1 << " columns: composed " << plain << " ms; a drag step over all together " << together << " ms, on one of them " << one << " ms, on each of them " << all
                     << " ms" << (level > 0 ? ", with an edit in every column " + std::to_string(parts) + " ms" : ""));
#if PQ_OPTIMIZED
    CHECK(together < 4.0);  // the master's EQ under the hand: at every step of the drag
#endif
  }
}
