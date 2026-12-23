// VS.11: what a dynamic band did, by the place in the song (src/views/src/visualizer/band_history.h), against a print of the track it
// is on: the app's playback link, its taps and the Visualizer's service, driven block by block. The track hears one tone that is
// loud and soft by turns, and the band cuts it by all of its Gain while it is loud. So the print itself says where in the song the
// cut has to be.
//   latency   a block that takes 3000 frames before the EQ, after it, both, on another track (this one is held back), a Track
//             Delay either way (the print has it, the lanes do not: LaneTime); round a loop's end; with silence between, in which the
//             track sleeps: the same columns after the print's as without any of it, give or take one (10 ms)
//   lanes     behind a Track Delay the Gain's lane is read where the band acted, on a track and on a group
//   revisions   a band that is made dynamic outdates its track's print, and so does each edit of it while it is; not while it is static
//             (src/app/src/visualizer_revisions.h)
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "../../src/app/src/visualizer_revisions.h"
#include "../../src/views/src/visualizer/band_history.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_panels.h"
#include "pq/document/modules_eq.h"
#include "pq/document/paint_eq.h"
#include "pq/views/fake_transport.h"
#include "visualizer_rig.h"

using namespace pq;
using namespace pq::doc;
using namespace visualizer_rig;
using views::visualizer::BandHistory;
using views::visualizer::BandMove;
using views::visualizer::LaneTime;

namespace {

constexpr Ticks kCol = dsp::PrintStore::kColumnTicks;
constexpr uint32_t kTone = 2;  // 520 Hz

struct Heard : Rig {
  views::FakeTransport transport;
  views::ViewContext ctx{transport};
  std::unique_ptr<BandHistory> h;
  TrackId a;
  DeviceId band;
  std::optional<PaintEq> eq;
  LaneTime lanes;  // a's Track Delay

  // Loud for a beat and soft for a beat, by the input's own time.
  explicit Heard(double soft = 0.02) {
    level = [soft](uint32_t c, int64_t t) { return c == kTone && (t / 24000) % 2 == 0 ? 1.0 : soft; };
    a = tone(kTone, "A");
  }
  ~Heard() { h.reset(); }
  void latency(TrackId t, double frames) {
    const DeviceId d = test_blocks::appendAfter(store, t, "atom:latency");
    test_blocks::dispatchEdit(store, ops::setDeviceSetting(*store.current(), d, "frames", frames));
  }
  DeviceId edit(const ops::PaintBandEdit& e) {
    const auto made = ops::paintBands(*store.current(), store.ids(), a, std::span(&e, 1), "EQ");
    REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
    dispatch(made->command);
    return made->devices.size() > 1 ? made->devices[1] : DeviceId{};
  }
  void dynamicBand() {
    ops::PaintBandEdit e;
    e.hz = kHz[kTone], e.q = 1.0, e.gainDb = -12.0, e.dynamic = true, e.thresholdDb = -40.0;
    band = edit(e);
  }
  void follow() {
    ctx.setAnalysisSource([this](DeviceId d) { return link->deviceAnalysisTap(d); }, kSr);
    ctx.setSignalTapSource([this](DeviceId d, std::string_view path) { return link->metaSignalTap(d, path, 0); });
    h = std::make_unique<BandHistory>(ctx);
    const std::vector<PaintEq> eqs = paintEqs(*store.current(), a);  // (whatever comes after it)
    REQUIRE(eqs.size() == 1);
    eq = eqs.front();
    h->follow(slot(a), &*eq, lanes);
    REQUIRE(h->following());
  }
  // Plays, and looks as often as a window would.
  void listen(double b) {
    for (double done = 0.0; done < b; done += 0.25) {
      beats(0.25);
      std::this_thread::sleep_for(std::chrono::milliseconds(12));  // (the feed reads on a thread of its own)
      (void)h->poll();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    (void)h->poll();
  }
  // At a tick of its lanes; at a column of the track's print.
  float doesAt(double lane) const {
    std::array<BandMove, 4> out;
    const size_t n = h->at(link->sourceSlot(a), lane, out);
    return n == 1 ? out[0].db : 0.0f;
  }
  float does(int64_t column) const { return doesAt(lanes.lane((static_cast<double>(column) + 0.5) * static_cast<double>(kCol))); }
  void trackDelay(float ms) {
    dispatch(SetTrackDelay{a, ms});
    lanes = LaneTime(store.current()->timeline, static_cast<double>(ms) * 1e-3);
  }
};

}  // namespace

TEST_CASE("VS.11 print: the band did it where the print has the sound that made it, whatever is late") {
  struct Case {
    const char* name;
    double before = 0.0, after = 0.0, other = 0.0;
    float delayMs = 0.0f;
    bool loop = false;
    double soft = 0.02;
  };
  // Half of what it does comes about a column after the sound (the attack), and the print sees the sound about one before it is there
  // (its windows): so two columns where nothing is late, and the same wherever something is, but for the grid of the columns.
  for (const Case& k : {Case{"nothing late"}, Case{"before the EQ", 3000.0}, Case{"after it", 0.0, 3000.0}, Case{"both", 3000.0, 4111.0}, Case{"another track", 0.0, 0.0, 5000.0},
                        Case{"a Track Delay", 0.0, 0.0, 0.0, 60.0f}, Case{"the other way", 0.0, 0.0, 0.0, -60.0f}, Case{"round a loop", 3000.0, 0.0, 0.0, 0.0f, true},
                        Case{"asleep between", 3000.0, 0.0, 0.0, 0.0f, false, 0.0}}) {
    const std::string name = k.name;
    CAPTURE(name);
    Heard x(k.soft);
    if (k.before > 0.0) x.latency(x.a, k.before);
    x.dynamicBand();
    if (k.after > 0.0) x.latency(x.a, k.after);
    if (k.other > 0.0) x.latency(x.tone(0, "B"), k.other);
    if (k.delayMs != 0.0f) x.trackDelay(k.delayMs);
    x.start();
    if (k.loop) x.link->setLoop({0, 6 * kPpq, true});
    x.svc->look(true);
    x.follow();
    x.beats(1.0);
    x.link->play(0);
    x.listen(k.loop ? 9.0 : 6.0);
    x.rest();
    // Where the tone comes up in the print, and where the band begins to do half of what it does.
    int found = 0;
    double least = 1e9, most = 0.0;
    std::string seen;
    const auto v = x.svc->prints().view();
    const auto loud = [&](int64_t c) {
      dsp::PrintStore::Region r;
      r.from = c * kCol, r.to = (c + 1) * kCol;
      r.fLo = 400.0f, r.fHi = 700.0f;
      return 10.0 * std::log10(std::max(v.energy(x.slot(x.a), std::span(&r, 1)) / static_cast<double>(kCol), 1e-9));
    };
    const int64_t last = (k.loop ? 6 : 5) * kPpq / kCol;
    for (int64_t c = 24; c + 24 < last; ++c) {
      // The first loud column after ten soft ones. (Loud it is 12 dB down by the band: −24 dB, soft −46.)
      if (loud(c) < -32.0) continue;
      bool soft = true;
      for (int64_t i = 2; i <= 10; ++i) soft = soft && loud(c - i) < -36.0;
      if (!soft) continue;
      int64_t at = -1;
      for (int64_t d = c - 20; d < c + 20 && at < 0; ++d)
        if (x.does(d) < -6.0f) at = d;
      REQUIRE(at >= 0);
      ++found;
      least = std::min(least, static_cast<double>(at - c)), most = std::max(most, static_cast<double>(at - c));
      seen += " " + std::to_string(at - c);
      CHECK(x.does(c - 6) > -1.0f);
      CHECK(x.does(c + 12) < -10.0f);
      c += 24;
    }
    MESSAGE(name << ": " << found << " times, columns from the print:" << seen);
    CHECK(found >= 2);
    CHECK(least >= 1.0);
    CHECK(most <= 3.0);
  }
}

TEST_CASE("VS.15 history: behind a Track Delay a dynamic band's Gain lane is read where the band acted, on a track and on a group") {
  for (const bool group : {false, true})
    for (const float ms : {0.0f, 500.0f, -500.0f}) {  // a beat
      CAPTURE(group);
      CAPTURE(ms);
      Heard x;
      if (group) {
        const auto g = ops::groupTracks(*x.store.current(), x.store.ids(), std::span(&x.a, 1), "G");
        test_blocks::dispatchEdit(x.store, g);
        x.a = g->tracks.at(0);  // (its EQ, its delay)
      }
      x.dynamicBand();
      // The band works in beats [3, 4) only: the tone is loud in the odd beats of the song.
      const std::vector<PaintEq> eqs = paintEqs(*x.store.current(), x.a);
      REQUIRE(eqs.size() == 1);
      auto lane = std::make_shared<AutomationLane>();
      lane->id = x.store.ids().lane();
      lane->param = ParamRef::device(eqs[0].bands.at(0).gain.block, kValueParam);
      lane->paramName = std::string(kValueParam);
      const auto off = static_cast<float>(paintPosition(BandRole::Gain, 0.0)), on = static_cast<float>(paintPosition(BandRole::Gain, -12.0));
      for (const auto& [at, v] : {std::pair{Ticks{0}, off}, {3 * kPpq, off}, {3 * kPpq, on}, {4 * kPpq, on}, {4 * kPpq, off}}) lane->points.push_back({at, v, 0.0f, x.store.ids().breakpoint()});
      x.dispatch(AddAutomationLane{x.a, std::move(lane)});
      if (ms != 0.0f) x.trackDelay(ms);
      x.start();
      x.svc->look(true);
      x.follow();
      x.beats(1.0);
      x.link->play(0);
      x.listen(8.0);
      x.rest();
      const auto at = [&](double beat) { return x.doesAt(beat * static_cast<double>(kPpq)); };
      MESSAGE((group ? "group " : "track ") << ms << " ms: " << at(1.5) << " " << at(2.5) << " " << at(3.5) << " " << at(4.5) << " " << at(5.5) << " dB");
      CHECK(at(3.5) < -10.0f);
      for (const double beat : {1.5, 2.5, 4.5, 5.5}) CHECK(std::fabs(at(beat)) < 0.5f);
    }
}

TEST_CASE("VS.11 revisions: a print is outdated by what cannot be predicted, and by nothing else") {
  Heard x;
  x.start();
  x.svc->look(true);
  x.beats(0.5);
  ops::PaintBandEdit e;
  e.hz = 520.0, e.q = 1.0, e.gainDb = -6.0;
  x.band = x.edit(e);
  x.landed();
  const uint32_t first = x.revision(x.a);
  ops::PaintBandEdit louder;
  louder.band = x.band, louder.gainDb = -9.0;
  (void)x.edit(louder);
  x.landed();
  CHECK(x.revision(x.a) == first);  // static: the picture of it is known
  ops::PaintBandEdit on;
  on.band = x.band, on.dynamic = true;
  (void)x.edit(on);
  x.landed();
  const uint32_t dynamic = x.revision(x.a);
  CHECK(dynamic > first);
  ops::PaintBandEdit threshold;
  threshold.band = x.band, threshold.thresholdDb = -20.0;
  (void)x.edit(threshold);
  x.landed();
  const uint32_t moved = x.revision(x.a);
  CHECK(moved > dynamic);
  // Another band, static: its doing is known beside the dynamic one.
  ops::PaintBandEdit other;
  other.hz = 3000.0, other.q = 1.0, other.gainDb = -3.0;
  const DeviceId second = x.edit(other);
  x.landed();
  const uint32_t before = x.revision(x.a);
  ops::PaintBandEdit turned;
  turned.band = second, turned.gainDb = -5.0;
  (void)x.edit(turned);
  x.landed();
  CHECK(x.revision(x.a) == before);
  // Static again: what it did is in the print, what it does now is not.
  ops::PaintBandEdit off;
  off.band = x.band, off.dynamic = false;
  (void)x.edit(off);
  x.landed();
  CHECK(x.revision(x.a) > before);
}
