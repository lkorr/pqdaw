// VS.0: dsp::ScrollServo and dsp::FrameClock (pq/dsp/scroll_servo.h): a scrolling display moves the same distance every
// frame however lumpily the audio arrives; stops, seeks and resumes.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>

#include "pq/dsp/scroll_servo.h"

using pq::dsp::FrameClock;
using pq::dsp::ScrollServo;

namespace {
constexpr double kSr = 48000.0;
// The newest position at time t when audio arrives `chunk` samples at a time.
double arrived(double t, double chunk) { return std::floor(t * kSr / chunk) * chunk; }
}  // namespace

TEST_CASE("ScrollServo: constant speed for sawtooth input, whatever the device buffer and the display") {
  for (const double chunk : {480.0, 1024.0, 2048.0})
    for (const double hz : {60.0, 144.0}) {
      const double frame = 1.0 / hz;
      ScrollServo s;
      double prev = 0.0, worst = 0.0, lag = 0.0;
      bool passed = false;
      const int frames = static_cast<int>(15.0 * hz), settled = static_cast<int>(5.0 * hz);
      for (int i = 0; i < frames; ++i) {
        const double t = i * frame, target = arrived(t, chunk), p = s.step(target, frame, kSr);
        passed = passed || p > target;
        if (i > settled) {
          worst = std::max(worst, std::fabs((p - prev) / (kSr * frame) - 1.0));
          lag = std::max(lag, t * kSr - p);
        }
        prev = p;
      }
      CAPTURE(chunk);
      CAPTURE(hz);
      CHECK(worst < 0.03);
      CHECK_FALSE(passed);
      CHECK(lag < 2.0 * chunk + 0.012 * kSr);
    }
}

// A worker's look slips against the display's frames, a whole look now and then: more rarely than the servo's window sees.
// Learned once (the reserve), then covered.
TEST_CASE("ScrollServo: a worker whose looks slip against the frames costs no hold once it has been seen") {
  for (const double chunk : {480.0, 1024.0})
    for (const double look : {0.0167, 0.0169, 0.0173, 0.0180, 0.0200, 0.0230})
      for (const double jitter : {0.0, 0.0007, 0.0030}) {
        ScrollServo s;
        uint32_t rnd = 1;
        double next = 0.0, seen = 0.0, prev = 0.0, worst = 0.0;
        const double frame = 1.0 / 60.0;
        for (int i = 0; i < 3600; ++i) {
          for (const double t = i * frame; next <= t;) {
            seen = arrived(next, chunk);
            rnd = rnd * 1664525u + 1013904223u;
            next += look + jitter * (rnd >> 8) / 16777216.0;
          }
          const double p = s.step(seen, frame, kSr);
          if (i > 1200) worst = std::max(worst, std::fabs((p - prev) / (kSr * frame) - 1.0));
          prev = p;
        }
        CAPTURE(chunk);
        CAPTURE(look);
        CAPTURE(jitter);
        CHECK(worst < 0.05);
      }
}

TEST_CASE("ScrollServo: a stop stops it dead at the newest audio; a resume waits once, then runs evenly") {
  const double frame = 1.0 / 60.0, chunk = 480.0;
  ScrollServo s;
  double t = 0.0, prev = 0.0;
  for (int i = 0; i < 600; ++i, t += frame) prev = s.step(arrived(t, chunk), frame, kSr);
  const double stop = arrived(t - frame, chunk);
  for (int i = 0; i < 60; ++i) {
    const double p = s.step(stop, frame, kSr);
    CHECK(p >= prev);  // never back
    CHECK(p <= stop);
    prev = p;
  }
  CHECK(prev == stop);
  // The audio goes on: held once while the margin builds up (≤ 40 ms), then no frame stands still again.
  int held = 0, heldLater = 0;
  bool moving = false;
  for (int i = 0; i < 300; ++i) {
    const double p = s.step(stop + arrived(i * frame, chunk), frame, kSr);
    CHECK(p >= prev);
    if (p > prev) moving = true;
    else if (moving) ++heldLater;
    else ++held;
    prev = p;
  }
  CHECK(held <= 4);
  CHECK(heldLater == 0);
}

// A stop can come while the position still waits for its margin (a short sound): what arrived is shown all the same. And
// stops teach nothing: the reserve is for audio that is late.
TEST_CASE("ScrollServo: whatever a stop cuts off is shown to the last sample; stopping often adds no lag") {
  const double frame = 1.0 / 60.0;
  for (const double len : {480.0, 960.0, 2400.0, 9600.0}) {
    ScrollServo s;
    double p = s.step(1000.0, frame, kSr);
    CHECK(p == 1000.0);  // the first look: a picture at rest is complete
    for (int i = 1; i < 60; ++i) p = s.step(1000.0 + std::min(len, arrived(i * frame, 480.0)), frame, kSr);
    CAPTURE(len);
    CHECK(p == 1000.0 + len);
  }
  auto lagAfter = [&](int stops) {
    ScrollServo s;
    double heard = 0.0, t = 0.0, lag = 0.0;
    for (int k = 0; k <= stops; ++k) {
      const double from = heard;
      for (int i = 1; i <= 120; ++i, t += frame) {
        heard = from + arrived(i * frame, 480.0);
        const double p = s.step(heard, frame, kSr);
        if (i > 60) lag = i == 61 ? heard - p : std::max(lag, heard - p);
      }
      for (int i = 0; i < 30; ++i) (void)s.step(heard, frame, kSr);
      CHECK(s.pos() == heard);
    }
    return lag;
  };
  CHECK(std::fabs(lagAfter(40) - lagAfter(1)) < 0.004 * kSr);
}

TEST_CASE("ScrollServo: a seek either way is a jump, not a ride; a gap in the calls is no measurement") {
  const double frame = 1.0 / 60.0;
  ScrollServo s;
  CHECK_FALSE(s.valid());
  for (int i = 0; i < 300; ++i) (void)s.step(arrived(i * frame, 480.0), frame, kSr);
  const double ahead = s.pos() + 2.0 * kSr;
  CHECK(s.step(ahead, frame, kSr) > ahead - 0.041 * kSr);  // a jump forward: there at once
  CHECK(s.pos() <= ahead);
  CHECK(s.step(1000.0, frame, kSr) <= 1000.0);  // back (a restarted stream)
  // Not called for a minute while the audio stood still (a face at rest): it goes on from there.
  ScrollServo r;
  double pos = 0.0;
  for (int i = 0; i < 300; ++i) pos = r.step(arrived(i * frame, 480.0), frame, kSr);
  for (int i = 0; i < 30; ++i) pos = r.step(arrived(299 * frame, 480.0), frame, kSr);
  const double base = arrived(299 * frame, 480.0);
  CHECK(pos == base);
  CHECK(r.step(base + 480.0, 60.0, kSr) == base);  // waits for its margin: no minute's worth of motion
  double worst = 0.0;
  for (int i = 1; i < 300; ++i) {
    const double p = r.step(base + 480.0 + arrived(i * frame, 480.0), frame, kSr);
    if (i > 60) worst = std::max(worst, std::fabs((p - pos) / (kSr * frame) - 1.0));
    pos = p;
  }
  CHECK(worst < 0.03);
}

TEST_CASE("FrameClock: steady steps under wake-up noise and a slightly wrong period, without drift") {
  FrameClock c;
  double real = 0.0, sum = 0.0, prevT = 0.0, lo = 1.0, hi = 0.0;
  for (int i = 1; i <= 3000; ++i) {
    const double t = i / 59.94 + ((i * 7919) % 100 - 50) * 2e-5;  // ± 1 ms
    const double out = c.step(t - prevT, 1.0 / 60.0);
    real += t - prevT;
    prevT = t;
    sum += out;
    if (i > 100) lo = std::min(lo, out), hi = std::max(hi, out);
  }
  CHECK(hi - lo < 0.0005);
  CHECK(std::fabs(sum - real) < 0.005);
  CHECK(c.step(0.0371, 0.0) == 0.0371);  // no display known: the time as measured
  CHECK(c.step(0.0085, 1.0 / 60.0) == 0.0085);  // not at the display's rate: likewise
  CHECK(std::fabs(c.step(0.0335, 1.0 / 60.0) - 2.0 / 60.0) < 1e-4);  // two refreshes
}
