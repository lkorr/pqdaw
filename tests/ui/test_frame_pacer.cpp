// OP.1: the frame loop's "one present per refresh" decision (pq/ui/frame_pacer.h, frameWait / waitForPassBeforeFrame)
// as a pure function of the clock, and a model of the loop on it: independent widget timers must not present more
// often than the display refreshes, and the first frame after idling is never held back.

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <memory>
#include <random>
#include <utility>
#include <vector>

#include "pq/ui/frame_pacer.h"
#include "pq/ui/test_driver.h"
#include "pq/ui/widget.h"

using namespace pq::ui;

namespace {

constexpr double kP = 1.0 / 60.0;

// The interactive loop over a set of periodic timers (each re-armed from the frame that drew it, like a widget
// timer), on a display whose passes are at k·period + phase. Returns the present times.
struct Model {
  double period = kP;         // the pacer's passes
  double display = 0.0;       // the window's display (0: unknown)
  double phase = 0.0;
  double drawCost = 0.0005;   // updateUi + drawFrame
  double flushLag = 0.0003;   // DwmFlush returns this long after the pass
  bool paced = true;          // false: the loop as it was before OP.1
  std::vector<double> timers; // periods

  std::vector<double> run(double seconds) const {
    std::vector<double> presents;
    std::vector<double> due(timers.size());
    for (size_t i = 0; i < timers.size(); ++i) due[i] = 0.0131 * static_cast<double>(i + 1);  // unrelated phases
    double now = 0.0, lastFrame = -1.0, lastPass = -1.0;
    auto nextPass = [&](double t) { return (std::floor((t - phase) / period) + 1.0) * period + phase; };
    while (now < seconds) {
      // The blocking wait: until the earliest timer (SDL_WaitEventTimeout rounds up to whole ms).
      const double wake = *std::min_element(due.begin(), due.end());
      if (wake > now) now += std::ceil((wake - now) * 1000.0) / 1000.0;
      if (paced) {
        const FrameWait w = frameWait(now, lastFrame, lastPass, period, display);
        if (w.kind == FrameWait::Kind::Pass) {
          now = nextPass(now) + flushLag;
          lastPass = now;
        } else if (w.kind == FrameWait::Kind::Sleep) {
          now += w.seconds + 0.0006;  // the timer's lateness
        }
        lastFrame = frameTime(w, lastFrame, now, display);
      }
      for (size_t i = 0; i < timers.size(); ++i)
        if (due[i] <= now) due[i] = now + timers[i];  // fired: drawn in this frame, re-armed
      now += drawCost;
      presents.push_back(now);
    }
    return presents;
  }
};

// The largest interval between presents from the `from`-th on. The second frame of a run is the one case that may
// come late (under two periods after the first): the first is drawn at once wherever in a pass it falls, no pass time
// is known yet, and the pacer then waits for a pass that may have just gone by. From then on the loop is locked.
double largestGap(const std::vector<double>& p, size_t from = 2) {
  double g = 0.0;
  for (size_t i = std::max<size_t>(from, 1); i < p.size(); ++i) g = std::max(g, p[i] - p[i - 1]);
  return g;
}

}  // namespace

TEST_CASE("frame pacer: the first frame, and a frame a period or more after the last, is never held back") {
  CHECK_FALSE(waitForPassBeforeFrame(5.0, -1.0, -1.0, kP));         // nothing presented yet
  CHECK_FALSE(waitForPassBeforeFrame(5.0, 5.0 - 1.001 * kP, 5.0 - 1.001 * kP, kP)); // one period
  CHECK_FALSE(waitForPassBeforeFrame(9.0, 5.0, 5.0, kP));           // after idling
  CHECK_FALSE(waitForPassBeforeFrame(9.0, 5.0, -1.0, kP));
  CHECK_FALSE(waitForPassBeforeFrame(1.0, 0.999, 0.999, 0.0));      // no period known: never waits
}

// AQ.3: how long the loop blocks before a turn.
TEST_CASE("frame pacer (AQ.3): a turn that drew nothing is followed by one a refresh later, not at once") {
  constexpr double kInf = std::numeric_limits<double>::infinity();
  CHECK(turnWait(5.0, {}, kP) == kInf);  // nothing due: until an event
  CHECK(turnWait(5.0, {.nextTimer = 5.25}, kP) == doctest::Approx(0.25));
  CHECK(turnWait(5.0, {.nextTimer = 4.9}, kP) == 0.0);
  // Damage is drawn at once, whatever the last turn did.
  CHECK(turnWait(5.0, {.drawDue = true, .idleTurn = 4.999}, kP) == 0.0);
  // A frame asked for: at once after a turn that drew; else a period after the one that did not, or the next timer.
  CHECK(turnWait(5.0, {.framesAsked = true}, kP) == 0.0);
  CHECK(turnWait(5.0, {.framesAsked = true, .idleTurn = 5.0 - 0.25 * kP}, kP) == doctest::Approx(0.75 * kP));
  CHECK(turnWait(5.0, {.framesAsked = true, .idleTurn = 5.0 - 1.001 * kP}, kP) == 0.0);
  CHECK(turnWait(5.0, {.framesAsked = true, .nextTimer = 5.001, .idleTurn = 5.0}, kP) == doctest::Approx(0.001));
  CHECK(turnWait(5.0, {.framesAsked = true, .idleTurn = 5.0}, 0.0) == doctest::Approx(1.0 / 60.0));  // no period known
  // Minimised it never draws: damage and frames wait for the window, timers run.
  CHECK(turnWait(5.0, {.drawDue = true, .framesAsked = true, .minimized = true}, kP) == kInf);
  CHECK(turnWait(5.0, {.drawDue = true, .framesAsked = true, .minimized = true, .nextTimer = 5.1}, kP) == doctest::Approx(0.1));
}

namespace {
// Asks for a frame in every frame; `moves`: and is another picture each time.
struct Poller : Widget {
  using Widget::Widget;
  bool moves = false;
  int polls = 0;
  void onFrame(double) override {
    ++polls;
    if (moves) markDirty();
    requestFrame();
  }
};
}  // namespace

TEST_CASE("frame pacer (AQ.3): a widget that asks for frames and changes nothing costs one turn per refresh") {
  for (const double hz : {60.0, 144.0}) {
    CAPTURE(hz);
    TestDriver d(64, 64);
    auto root = std::make_unique<Widget>("root");
    Poller& p = root->add<Poller>("poller");
    d.tree().setRoot(std::move(root));
    d.step();
    CHECK(d.runLoop(1.0, 1.0 / hz).turns == 0);  // idle: nothing asked, nothing runs
    p.requestFrame();
    (void)d.runLoop(0.1, 1.0 / hz);
    p.polls = 0;
    const TestDriver::Loop still = d.runLoop(1.0, 1.0 / hz);  // was: as often as the loop can (50 000)
    CHECK(still.frames == 0);
    CHECK(still.turns <= static_cast<uint32_t>(hz) + 1);
    CHECK(p.polls >= static_cast<int>(hz) - 2);  // and it is still served at the display's rate
    p.moves = true;
    const TestDriver::Loop moving = d.runLoop(1.0, 1.0 / hz);  // an animation keeps the display's rate
    CHECK(moving.frames >= static_cast<uint32_t>(hz) - 2);
    CHECK(moving.turns <= static_cast<uint32_t>(hz) + 2);
  }
}

TEST_CASE("frame pacer: a second frame in the pass of the last present waits; one in the next pass does not") {
  const double pass = 2.0;  // the pacer returned here; the frame was presented 1 ms later
  const double present = pass + 0.001;
  CHECK(waitForPassBeforeFrame(pass + 0.004, present, pass, kP));
  CHECK(waitForPassBeforeFrame(pass + 0.8 * kP, present, pass, kP));
  // Within the tolerance of the next pass: counted as that pass (a wait there could skip a whole one).
  CHECK_FALSE(waitForPassBeforeFrame(pass + (1.0 - 0.5 * kPassTolerance) * kP, present, pass, kP));
  // An unpaced present late in a pass, then a frame early in the next one: not held back.
  const double late = pass + 0.7 * kP;
  CHECK_FALSE(waitForPassBeforeFrame(pass + 1.05 * kP, late, pass, kP));
  CHECK(waitForPassBeforeFrame(pass + 0.85 * kP, late, pass, kP));
  // A present, then a pacer wait (the loop's "another frame is already due" step): the next frame belongs to the new
  // pass and is drawn without a second wait.
  CHECK_FALSE(waitForPassBeforeFrame(pass + 0.0002, pass - 0.6 * kP, pass, kP));
}

TEST_CASE("frame pacer: without a recent pass time, a frame less than a period after the last asks the pacer") {
  CHECK(waitForPassBeforeFrame(10.004, 10.0, -1.0, kP));
  CHECK(waitForPassBeforeFrame(10.004 + kPassMaxAge, 10.0 + kPassMaxAge, 9.5, kP));
  CHECK_FALSE(waitForPassBeforeFrame(10.004 + kP, 10.0, -1.0, kP));
}

TEST_CASE("frame pacer: independent widget timers fold into one frame per pass (was the union of their ticks)") {
  // The timers of a playing arrangement with faces: the playhead (1/144 s), meters and faces (1/60 s), the device
  // ring (1/30 s), the position readout (4 ms).
  Model m;
  m.timers = {1.0 / 144.0, 1.0 / 60.0, 1.0 / 60.0, 1.0 / 30.0, 0.004};
  m.paced = false;
  const size_t before = m.run(10.0).size();
  CHECK(before > 1000);  // the audit's 85 - 109 per second, and more with the 4 ms readout
  for (const double phase : {0.0, 0.004, 0.0111}) {
    m.paced = true;
    m.phase = phase;
    const std::vector<double> p = m.run(10.0);
    CHECK(p.size() <= 602);
    CHECK(p.size() >= 590);                // and not fewer: every pass gets its frame
    CHECK(largestGap(p) < 1.2 * kP);       // no pass skipped
    CHECK(largestGap(p, 1) < 2.0 * kP);    // the start: see largestGap
  }
}

TEST_CASE("frame pacer: one 60 Hz timer on a 60 Hz display keeps its rate (no skipped passes)") {
  // The hazard of a plain "wait if less than a period since the last present": a timer whose period is the display's
  // fires right around a pass, and a wait just after it skips to the next one (a 2-period gap, 30 fps).
  for (const double phase : {0.0, 0.003, 0.008, 0.013, 0.016}) {
    Model m;
    m.timers = {1.0 / 60.0};
    m.phase = phase;
    const std::vector<double> p = m.run(10.0);
    CHECK(p.size() <= 601);
    CHECK(p.size() >= 540);            // the timer's own rate (its period + the wait's rounding up to whole ms)
    CHECK(largestGap(p) < 1.5 * kP);
  }
}

TEST_CASE("frame pacer: at 144 Hz the same timers present at most once per pass") {
  Model m;
  m.period = 1.0 / 144.0;
  m.timers = {1.0 / 144.0, 1.0 / 60.0, 1.0 / 60.0, 0.004};
  const std::vector<double> p = m.run(5.0);
  CHECK(p.size() <= 5 * 144 + 2);
  CHECK(largestGap(p) < 1.5 * m.period + 0.001);
}

TEST_CASE("frame pacer: a display slower than the pacer's passes is paced by time, one present per refresh") {
  // DwmFlush follows the primary monitor (100 Hz here); the window is on a 60 Hz one.
  const double pass = 0.01;
  CHECK(frameWait(5.004, 5.0, 5.0, pass, kP).kind == FrameWait::Kind::Sleep);
  CHECK(frameWait(5.004, 5.0, 5.0, pass, kP).seconds == doctest::Approx(kP - 0.004));
  CHECK(frameWait(5.0 + 1.001 * kP, 5.0, 5.0, pass, kP).kind == FrameWait::Kind::None);
  CHECK(frameWait(5.004, -1.0, -1.0, pass, kP).kind == FrameWait::Kind::None);
  // The same or a faster display, or an unknown one: the pacer's passes.
  CHECK(frameWait(5.004, 5.0, 5.0, kP, kP).kind == FrameWait::Kind::Pass);
  CHECK(frameWait(5.004, 5.0, 5.0, kP, 1.0 / 59.94).kind == FrameWait::Kind::Pass);
  CHECK(frameWait(5.004, 5.0, 5.0, kP, 0.01).kind == FrameWait::Kind::Pass);
  CHECK(frameWait(5.004, 5.0, 5.0, kP, 0.0).kind == FrameWait::Kind::Pass);
  // No pacer: by time when the display is known, unpaced otherwise.
  CHECK(frameWait(5.004, 5.0, -1.0, 0.0, kP).kind == FrameWait::Kind::Sleep);
  CHECK(frameWait(5.004, 5.0, -1.0, 0.0, 0.0).kind == FrameWait::Kind::None);

  Model m;
  m.period = pass;
  m.display = kP;
  m.timers = {1.0 / 144.0, 1.0 / 60.0, 1.0 / 60.0, 1.0 / 30.0, 0.004};
  const std::vector<double> p = m.run(10.0);
  CHECK(p.size() <= 601);
  CHECK(p.size() >= 598);  // on the grid: the timer's lateness and the draw time do not lower the rate
  CHECK(largestGap(p) < 1.2 * kP);
  // frameTime: a held frame takes its slot; one whose timer came back very late, or that was not held, the clock.
  const FrameWait held{FrameWait::Kind::Sleep, 0.004};
  CHECK(frameTime(held, 5.0, 5.0 + kP + 0.001, kP) == 5.0 + kP);
  CHECK(frameTime(held, 5.0, 5.0 + 1.6 * kP, kP) == 5.0 + 1.6 * kP);
  CHECK(frameTime({}, 5.0, 7.0, kP) == 7.0);
  CHECK(frameTime({FrameWait::Kind::Pass, 0.0}, 5.0, 5.01, kP) == 5.01);
}

TEST_CASE("frame pacer: sleep is a timed kernel wait") {
  FramePacer pacer;
  const auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < 10; ++i) pacer.sleep(0.005);
  const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  CHECK(s >= 0.045);
  CHECK(s < 1.0);  // loose: a loaded machine
  pacer.sleep(0.0);
  pacer.sleep(-1.0);
}

TEST_CASE("frame pacer: the pacer reports a plausible refresh period") {
  FramePacer pacer;
  const double p = pacer.period();
  CHECK(p > 1.0 / 1000.0);
  CHECK(p < 1.0 / 20.0);
  CHECK(pacer.period() == p);  // cached
}

// VS.26: the interactive loop with a playhead line that wakes per pixel (nextFrameTick), a view drawn in every frame (the
// 3D picture) and readouts, on jittering passes, wake-ups and draw times. What the display shows in each of its refreshes:
// the picture last presented before it. (Paced by time nobody knows that display's phase: its refreshes are the loop's slots.)
namespace {

struct Motion {
  double hz = 144.0;      // the display
  bool timed = false;     // paced by time: the pacer follows another display
  double perFrame = 1.0;  // the line's speed, pixels per refresh
  bool everyFrame = false, readouts = false;
  uint32_t seed = 1;

  struct Result {
    uint32_t refreshes = 0, frames = 0;
    uint32_t lineOff = 0;       // refreshes that show the line where an even motion is not within a tenth of a refresh
    double uneven = 0.0;        // the most a step of the view differs from a period (of a period)
    uint32_t looksWithout = 0;  // looks at the line that found it on the same pixel
    uint32_t looks = 0;
  };

  Result run(double seconds) const {
    const double P = 1.0 / hz, phase = 0.0017;
    std::mt19937 rng(seed);
    auto random = [&](double lo, double hi) { return lo + (hi - lo) * std::uniform_real_distribution<double>(0.0, 1.0)(rng); };
    auto passAfter = [&](double t) { return std::floor((t - phase) / P) + 1.0; };
    ReadoutGrid grid{};
    FrameClock clock;
    double now = 0.011, lastFrame = -1.0, lastPass = -1.0, at = 0.0, slot = 0.0;
    double lineDue = 0.0, meterDue = readouts ? 0.02 : 1e300;
    double line = -1.0, view = 0.0;  // the pixel the line is on, the time of the view's picture
    bool dirty = false;
    Result r;
    struct Shown { double pass, line, view; };
    std::vector<Shown> shown;
    const double speed = perFrame / P;
    auto update = [&] {
      grid = readoutGrid(grid, 60.0, P, timed ? clock.slot(lastFrame, P) : lastPass);
      at = clock.at(now, P, timed ? lastFrame : lastPass);
      if (lineDue <= now) {
        const double x = speed * at, px = std::floor(x);
        ++r.looks;
        if (px != line) dirty = true;
        else ++r.looksWithout;
        line = px;
        lineDue = nextFrameTick(grid, P, now, std::min((px + 1.0001 - x) / speed, 0.1));
      }
      if (meterDue <= now) dirty = true, meterDue = nextReadoutTick(grid, now);
      if (everyFrame && at != view) dirty = true, view = at;
    };
    while (now < seconds) {
      const double due = everyFrame ? now : std::min(lineDue, meterDue);
      if (const double left = due - now; left > 0.0) now += left < 0.002 ? left + random(0.0, 0.0004) : std::ceil(left * 1000.0) / 1000.0;
      update();
      if (!dirty) {
        if (everyFrame) now += 0.0001;
        continue;
      }
      const FrameWait w = timed ? frameWait(now, lastFrame, lastPass, 0.01 * P, P) : frameWait(now, lastFrame, lastPass, P, P);
      auto pass = [&] { now = passAfter(now) * P + phase + random(0.0001, 0.0009), lastPass = now; };
      if (w.kind == FrameWait::Kind::Pass) pass();
      else if (w.kind == FrameWait::Kind::Sleep) now += w.seconds + random(0.0, 0.0006);
      const double was = lastFrame;
      lastFrame = frameTime(w, lastFrame, now, P);
      slot += std::max(1.0, std::round((lastFrame - was) / P));
      if (w.kind != FrameWait::Kind::None) update();
      now += random(0.0004, 0.0012);  // updated and drawn
      dirty = false;
      ++r.frames;
      const Shown s{timed ? slot : passAfter(now), line, view};
      if (!shown.empty() && shown.back().pass == s.pass) shown.back() = s;
      else shown.push_back(s);
      update();  // (another frame due: the loop waits for the pass first)
      if (!timed && (dirty || everyFrame || lastPass < 0.0 || now - lastPass >= 5.0)) pass();  // (or the pass time is old)
    }
    // Every refresh from the 20th on, against an even motion as late as this one is most of the time.
    std::vector<std::pair<double, double>> each;  // a refresh, the line there
    size_t i = 0;
    for (double k = shown.front().pass + 20.0; k < shown.back().pass; k += 1.0) {
      while (i + 1 < shown.size() && shown[i + 1].pass <= k) ++i;
      each.emplace_back(k, shown[i].line);
      if (everyFrame && i > 0 && shown[i].pass == k) r.uneven = std::max(r.uneven, std::fabs((shown[i].view - shown[i - 1].view) / P - (shown[i].pass - shown[i - 1].pass)));
    }
    r.refreshes = static_cast<uint32_t>(each.size());
    r.lineOff = r.refreshes;
    const double about = each.front().first - (each.front().second / speed - phase) / P;
    for (double lag = about - 2.0 - 1.0 / perFrame; lag < about + 1.0; lag += 0.02) {
      uint32_t off = 0;
      for (const auto& [k, px] : each) {
        const double x = speed * ((k - lag) * P + phase);
        off += std::max(px - x, x - px - 1.0) > 0.1 * perFrame ? 1u : 0u;
      }
      r.lineOff = std::min(r.lineOff, off);
    }
    return r;
  }
};

}  // namespace

TEST_CASE("frame clock (VS.26): what moves with time is another picture in every refresh, evenly") {
  uint32_t seed = 1;
  for (const bool timed : {false, true})
    for (const double hz : {60.0, 100.0, 144.0})
      for (const double perFrame : {0.21, 0.66, 1.0, 1.37, 6.3})
        for (const bool everyFrame : {false, true})
          for (const bool readouts : {false, true}) {
            const Motion m{hz, timed, perFrame, everyFrame, readouts, seed++};
            CAPTURE(timed);
            CAPTURE(hz);
            CAPTURE(perFrame);
            CAPTURE(everyFrame);
            CAPTURE(readouts);
            const Motion::Result r = m.run(20.0);
            CHECK(r.uneven < 0.01);                                   // the view: a period's time further in every refresh
            CHECK(r.lineOff <= r.refreshes / 50);                     // the line: where it should be (but for a frame drawn too late)
            CHECK(r.looksWithout <= r.looks / 50 + 2);                // it is looked at when it has moved …
            CHECK(r.looks <= static_cast<uint32_t>(20.0 * hz * std::min(1.0, perFrame) * 1.03) + 3);
            if (!everyFrame && !readouts) CHECK(r.frames <= r.looks);  // … and drawn once per pixel, once per refresh at most
          }
}
