// T6.4: live note input in the engine (pq/engine/live_input.h): routing per (port, channel), the stamp → frame map
// (exact at any block size, smoothed under callback jitter), held notes (re-routes, sustain, retrigger, All Notes Off,
// ring overflow), pitch bend, the computer keyboard's table, the record tap, 10k events/s for 60 s without a drop or a
// stuck note, the Engine merge (timeline + auditions + live), and RtScope cleanliness; T6.9: the capture rings.
#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <thread>
#include <vector>

#include "pq/core/alloc_trap.h"
#include "pq/core/rt_scope.h"
#include "pq/engine/block_adapter.h"
#include "pq/engine/engine.h"
#include "pq/engine/host_clock.h"
#include "pq/engine/live_input.h"

namespace {

namespace e = pq::engine;
using e::LiveInput;
using e::LivePitch;
using e::RawMidi;

constexpr double kSr = 48000.0;

LivePitch pitchOf(int32_t key, float transpose = 0.0f) {
  LivePitch p;
  p.id = pq::tuning::PitchId::fromDegree(((key - 60) % 12 + 12) % 12, (key - 60 >= 0 ? (key - 60) / 12 : (key - 71) / 12));
  p.hz = static_cast<float>(440.0 * std::exp2((key - 69 + transpose) / 12.0));
  p.noteDegree = static_cast<float>(key - 60);
  return p;
}

e::LiveTrackDesc track(uint32_t slot, uint32_t sources, uint8_t channel = 0, float transpose = 0.0f, bool keyboard = false) {
  e::LiveTrackDesc t;
  t.slot = slot;
  t.sources = sources;
  t.channel = channel;
  for (int32_t k = 0; k < 128; ++k) t.keys.push_back(pitchOf(k, transpose));
  if (keyboard)
    for (uint32_t i = 0; i < e::kKeyboardKeys; ++i) {
      const int32_t d = e::keyboardEquave(static_cast<uint8_t>(i)) * 12 + e::keyboardStep(static_cast<uint8_t>(i));
      t.keyboard.push_back(pitchOf(60 + d, transpose));
    }
  return t;
}

std::unique_ptr<const e::LiveRouteImage> image(std::vector<e::LiveTrackDesc> tracks) {
  e::LiveRouteDesc d;
  d.tracks = std::move(tracks);
  auto r = e::LiveRouteImage::build(d);
  REQUIRE(r.ok());
  return std::move(r.value());
}

RawMidi msg(uint8_t port, uint8_t status, uint8_t d1, uint8_t d2, int64_t stamp = 0) {
  RawMidi m;
  m.stamp = stamp;
  m.port = port;
  m.status = status;
  m.d1 = d1;
  m.d2 = d2;
  return m;
}

// A stand-alone input with the host clock in samples (clockHz = the sample rate), so stamps are frames.
struct Rig {
  std::shared_ptr<e::LivePorts> ports;
  std::unique_ptr<LiveInput> in;
  int64_t now = 0;
  Rig(uint32_t ring = 4096, uint32_t maxHeld = 1024) {
    ports = std::make_shared<e::LivePorts>(ring);
    e::LiveInputConfig c;
    c.sampleRate = kSr;
    c.clockHz = kSr;
    c.maxHeld = maxHeld;
    in = std::make_unique<LiveInput>(c, ports);
  }
  void push(const RawMidi& m) { REQUIRE(ports->push(m.port, m)); }
  // One block: process, then the events of each slot in `slots`.
  std::map<uint32_t, std::vector<e::NoteEvent>> block(uint32_t frames, std::initializer_list<uint32_t> slots,
                                                       int64_t hostTime = 0) {
    LiveInput::Block b;
    b.start = now;
    b.frames = frames;
    b.hostTime = hostTime;
    std::map<uint32_t, std::vector<e::NoteEvent>> out;
    e::EventBuffer buf(256);
    {
      pq::RtScope rt;
      in->process(b);
    }
    for (uint32_t s : slots) {
      buf.clear();
      {
        pq::RtScope rt;
        in->emit(s, now, frames, buf);
      }
      for (uint32_t i = 0; i < buf.size(); ++i) out[s].push_back(buf.list().events[i]);
    }
    now += frames;
    return out;
  }
};

}  // namespace

TEST_CASE("live input: routes by port and channel; note-off reaches the slot of its note-on after a re-route") {
  Rig r;
  // Slot 3: every port, every channel. Slot 5: port 1, channel 2 only, a semitone up.
  r.in->publish(image({track(3, (1u << e::kLivePorts) - 1), track(5, 1u << 1, 2, 1.0f)}));
  r.push(msg(0, 0x90, 60, 100));        // port 0 ch 1 → slot 3 only
  r.push(msg(1, 0x91, 64, 80));         // port 1 ch 2 → slots 3 and 5
  auto ev = r.block(64, {3, 5});
  REQUIRE(ev[3].size() == 2);
  REQUIRE(ev[5].size() == 1);
  CHECK(ev[3][0].kind == e::NoteEventKind::NoteOn);
  CHECK(ev[3][0].hz == doctest::Approx(261.6256f));
  CHECK(ev[3][0].velocity == doctest::Approx(100.0f / 127.0f));
  CHECK(ev[3][0].noteId >= 0xE0000000u);
  CHECK(ev[3][0].noteId < 0xF0000000u);
  CHECK(ev[3][1].hz == doctest::Approx(329.6276f));
  CHECK(ev[5][0].hz == doctest::Approx(349.2282f));  // the transposed table
  CHECK(r.in->heldNotes() == 3);
  // Re-routed: nothing listens any more. The note-offs still go where the notes are.
  r.in->publish(image({}));
  r.push(msg(0, 0x80, 60, 0));
  r.push(msg(1, 0x91, 64, 0));  // velocity 0 = note-off
  ev = r.block(64, {3, 5});
  REQUIRE(ev[3].size() == 2);
  REQUIRE(ev[5].size() == 1);
  CHECK(ev[3][0].kind == e::NoteEventKind::NoteOff);
  CHECK(ev[5][0].kind == e::NoteEventKind::NoteOff);
  CHECK(r.in->heldNotes() == 0);
  CHECK(r.in->idle() == false);  // emitted events are dropped at the next block
  r.block(64, {});
  CHECK(r.in->idle());
  r.in->collect(false);
}

TEST_CASE("live input: a stamped event plays at stamp + latency, to the frame, at any block size and block offset") {
  for (const uint32_t bs : {1u, 7u, 32u, 64u, 100u, 256u, 1024u}) {
    for (const uint32_t perCallback : {1u, 4u}) {  // engine blocks per device callback (a BlockAdapter's direct mode)
      CAPTURE(bs);
      CAPTURE(perCallback);
      Rig r;
      r.in->publish(image({track(0, 1u)}));
      const uint32_t latency = bs * perCallback;  // one device period
      r.in->setLatency(latency);
      constexpr int64_t kHost0 = 1'000'000;  // host clock = engine time + kHost0 (in frames)
      std::mt19937 rng(bs * 31 + perCallback);
      std::vector<int64_t> want, got;
      int64_t nextStamp = 3;
      bool on = true;
      for (uint32_t cb = 0; cb < 4000 / bs + 40; ++cb) {
        const int64_t devStart = r.now;
        // Everything stamped before this callback started reaches it.
        while (nextStamp < devStart) {
          r.push(msg(0, on ? 0x90 : 0x80, 60, 100, kHost0 + nextStamp));
          want.push_back(nextStamp + latency);
          on = !on;
          nextStamp += 1 + static_cast<int64_t>(rng() % (2 * bs + 5));
        }
        for (uint32_t k = 0; k < perCallback; ++k) {
          LiveInput::Block b;
          b.start = r.now;
          b.frames = bs;
          b.hostTime = kHost0 + devStart;
          b.hostOffset = static_cast<int32_t>(k * bs);
          r.in->process(b);
          e::EventBuffer buf(256);
          r.in->emit(0, r.now, bs, buf);
          for (uint32_t i = 0; i < buf.size(); ++i) got.push_back(r.now + buf.list().events[i].frame);
          r.now += bs;
        }
      }
      REQUIRE(got.size() <= want.size());
      want.resize(got.size());
      CHECK(got.size() > 30);
      CHECK(got == want);
      CHECK(r.in->stats().lateEvents == 0);
    }
  }
}

TEST_CASE("live input: the clock filter smooths callback jitter (constant latency within a fraction of the jitter)") {
  Rig r;
  r.in->publish(image({track(0, 1u)}));
  constexpr uint32_t bs = 64;
  r.in->setLatency(256);
  std::mt19937 rng(7);
  std::uniform_int_distribution<int> jitter(-48, 48);  // ±1 ms of callback jitter
  constexpr int64_t kHost0 = 5'000'000;
  double worst = 0.0;
  int64_t stamp = 100;
  bool on = true;
  for (int cb = 0; cb < 20000; ++cb) {
    const int64_t devStart = r.now;
    std::vector<int64_t> due;
    while (stamp < devStart - 48) {
      r.push(msg(0, on ? 0x90 : 0x80, 60, 100, kHost0 + stamp));
      due.push_back(stamp + 256);
      on = !on;
      stamp += 97;
    }
    LiveInput::Block b;
    b.start = r.now;
    b.frames = bs;
    b.hostTime = kHost0 + devStart + jitter(rng);  // the callback ran a little early or late
    r.in->process(b);
    if (cb > 2000)  // after the filter settled
      for (int64_t s : due) worst = std::max(worst, std::fabs(static_cast<double>(r.in->engineTimeOf(kHost0 + s) - s)));
    e::EventBuffer buf(256);
    r.in->emit(0, r.now, bs, buf);
    r.now += bs;
  }
  MESSAGE("worst schedule error after settling: " << worst << " frames (callback jitter ±48)");
  CHECK(worst <= 16.0);
}

// VS.26: the clock behind it (pq/engine/host_clock.h), which the shown playhead runs on too.
TEST_CASE("host clock: callbacks that jitter, come in pairs, pause or move on: a steady line, never pulled about") {
  constexpr double kHz = 1e7, kRate = 48000.0;
  constexpr int64_t kHost0 = 7'000'000'000, kFrames = 2048;
  auto ms = [&](double ticks) { return ticks / kHz * 1e3; };
  std::mt19937 rng(11);
  e::HostClock c;
  c.prepare(kHz, kRate);
  CHECK_FALSE(c.known());
  const double each = static_cast<double>(kFrames) / kRate * kHz;
  double t = static_cast<double>(kHost0);
  int64_t frame = 0;
  auto call = [&](double late) {
    c.update(static_cast<int64_t>(t + late), frame);
    t += each, frame += kFrames;
  };
  // Every other callback comes 41 ms late, together with the next one: their mean, evenly.
  double least = 1e300, most = -1e300;
  for (int n = 0; n < 2000; ++n) {
    call((n % 2 == 0 ? 0.95 : 0.0) * each + std::uniform_real_distribution<>(0.0, 5000.0)(rng));
    if (n < 400) continue;
    const double off = c.hostAt(frame) - t;
    least = std::min(least, off), most = std::max(most, off);
  }
  CHECK(ms(most - least) < 1.5);
  CHECK(ms(most) < 24.0);
  CHECK(ms(least) > 18.0);
  CHECK(c.lateFrames() > 0.4 * static_cast<double>(kFrames));
  CHECK(c.frameAt(static_cast<int64_t>(std::llround(c.hostAt(frame)))) == frame);

  // One callback after the other again, up to 0.5 ms late.
  c.prepare(kHz, kRate);
  for (int n = 0; n < 500; ++n) call(std::uniform_real_distribution<>(0.0, 5000.0)(rng));
  CHECK(std::fabs(ms(c.hostAt(frame) - t) - 0.25) < 0.1);
  t += 0.005 * kHz;  // the stream stood still for 5 ms: no jitter, taken over after a few callbacks
  for (int n = 0; n < 6; ++n) call(std::uniform_real_distribution<>(0.0, 5000.0)(rng));
  CHECK(std::fabs(ms(c.hostAt(frame) - t) - 0.25) < 0.3);
  t += 1.0 * kHz;  // … for a second: at once
  call(0.0);
  CHECK(std::fabs(ms(c.hostAt(frame) - t)) < 0.01);
  const double was = c.hostAt(frame);
  c.update(0, frame);  // a block without a stamp says nothing
  CHECK(c.hostAt(frame) == was);
}

// Notes are placed by this line, so it must not run after what is over in a moment.
TEST_CASE("host clock: a thread held up for a moment, or woken on another clock's tick, does not pull the notes about") {
  constexpr double kHz = 1e7, kRate = 48000.0;
  std::mt19937 rng(17);
  const auto little = [&] { return std::uniform_real_distribution<>(0.0, 0.0003)(rng); };
  // The furthest a stamp's frame lies from where it would be on time, in ms, over 40 s; `late`: seconds after its time that
  // the callback beginning at t (seconds of the stream) comes.
  const auto worst = [&](uint32_t frames, const auto& late) {
    e::HostClock c;
    c.prepare(kHz, kRate);
    double most = 0.0, before = 0.0;
    for (int64_t f = 0; f < static_cast<int64_t>(40.0 * kRate); f += frames) {
      const double t = static_cast<double>(f) / kRate, at = std::max(before, t + late(t) + little());
      before = at + 1e-5;
      c.update(static_cast<int64_t>((1000.0 + at) * kHz), f);
      if (t > 2.0) most = std::max(most, std::fabs(static_cast<double>(c.frameAt(static_cast<int64_t>((1000.0 + t) * kHz)) - f)) / kRate * 1e3);
    }
    return most;
  };
  for (const uint32_t frames : {64u, 128u, 256u, 512u}) {
    CAPTURE(frames);
    CHECK(worst(frames, [](double t) { return t - std::floor(t) < 0.02 ? 0.005 : 0.0; }) < 1.5);  // busy for 20 ms, once a second
  }
  // A driver that is woken every 10 ms and asked for 512 frames (10.7 ms): 0 to 10 ms late in turn, 5 ms on average.
  CHECK(worst(512, [](double t) { return std::ceil(t * 100.0) / 100.0 - t; }) < 7.0);
  // The stream really stood still, for 7 ms: known once it has lasted for 50 ms.
  for (const uint32_t frames : {128u, 512u}) {
    CAPTURE(frames);
    e::HostClock c;
    c.prepare(kHz, kRate);
    double t = 1000.0;
    int64_t f = 0;
    const auto run = [&](double seconds) {
      for (const double end = t + seconds; t < end; f += frames, t += static_cast<double>(frames) / kRate)
        c.update(static_cast<int64_t>((t + little()) * kHz), f);
    };
    run(2.0);
    t += 0.007;
    run(0.03);
    CHECK(t - c.hostAt(f) / kHz > 0.004);
    run(0.04);
    CHECK(std::fabs(c.hostAt(f) / kHz - t) < 0.0005);
  }
}

TEST_CASE("live input: sustain pedal, retrigger, All Notes Off") {
  Rig r;
  r.in->publish(image({track(2, 1u)}));
  r.push(msg(0, 0xB0, 64, 127));  // pedal down
  r.push(msg(0, 0x90, 60, 100));
  r.push(msg(0, 0x80, 60, 0));    // held by the pedal
  auto ev = r.block(64, {2});
  REQUIRE(ev[2].size() == 1);
  CHECK(r.in->heldNotes() == 1);
  r.push(msg(0, 0x90, 60, 90));  // struck again: the sustained note ends first
  ev = r.block(64, {2});
  REQUIRE(ev[2].size() == 2);
  CHECK(ev[2][0].kind == e::NoteEventKind::NoteOff);
  CHECK(ev[2][1].kind == e::NoteEventKind::NoteOn);
  CHECK(ev[2][0].noteId != ev[2][1].noteId);
  r.push(msg(0, 0x80, 60, 0));
  r.push(msg(0, 0x90, 62, 90));
  r.push(msg(0, 0xB0, 64, 0));  // pedal up: the sustained 60 ends, 62 is still held
  ev = r.block(64, {2});
  CHECK(r.in->heldNotes() == 1);
  r.push(msg(0, 0xB0, 123, 0));  // All Notes Off
  ev = r.block(64, {2});
  REQUIRE(ev[2].size() == 1);
  CHECK(ev[2][0].kind == e::NoteEventKind::NoteOff);
  CHECK(r.in->heldNotes() == 0);
}

TEST_CASE("live input: pitch bend glides held notes from their key's Hz; a note-on under a bend starts bent") {
  Rig r;
  e::LiveRouteDesc d;
  d.tracks = {track(1, 1u)};
  d.bendSemitones[0] = 12.0f;
  auto img = e::LiveRouteImage::build(d);
  REQUIRE(img.ok());
  r.in->publish(std::move(img.value()));
  r.push(msg(0, 0x90, 69, 100));
  r.push(msg(0, 0xE0, 0, 0x60));  // (0x60 << 7) = 12288: +0.5 of the range = +6 semitones
  auto ev = r.block(64, {1});
  REQUIRE(ev[1].size() == 2);
  CHECK(ev[1][0].hz == doctest::Approx(440.0f));
  CHECK(ev[1][1].kind == e::NoteEventKind::Pitch);
  CHECK(ev[1][1].hz == doctest::Approx(440.0f * std::sqrt(2.0f)));
  CHECK(ev[1][1].rampFrames == 96);  // 2 ms
  r.push(msg(0, 0x90, 57, 100));     // under the bend
  ev = r.block(64, {1});
  REQUIRE(ev[1].size() == 1);
  CHECK(ev[1][0].hz == doctest::Approx(220.0f * std::sqrt(2.0f)));
  r.push(msg(0, 0xE0, 0, 0x40));  // centre: both back to their keys
  ev = r.block(64, {1});
  REQUIRE(ev[1].size() == 2);
  CHECK(ev[1][0].hz == doctest::Approx(440.0f));
  CHECK(ev[1][1].hz == doctest::Approx(220.0f));
}

TEST_CASE("live input: a ring overflow releases the port's held notes (never a stuck note)") {
  Rig r(16);
  r.in->publish(image({track(4, 3u)}));
  r.push(msg(0, 0x90, 60, 100));
  r.push(msg(1, 0x90, 61, 100));
  r.block(64, {4});
  CHECK(r.in->heldNotes() == 2);
  for (int i = 0; i < 40; ++i) (void)r.ports->push(0, msg(0, 0xB0, 1, static_cast<uint8_t>(i)));  // a flood: 24 lost
  CHECK(r.ports->overflows(0) == 24);
  auto ev = r.block(64, {4});
  REQUIRE(ev[4].size() == 1);
  CHECK(ev[4][0].kind == e::NoteEventKind::NoteOff);
  CHECK(r.in->heldNotes() == 1);  // port 1's note is untouched
  CHECK(r.in->stats().overflowReleases == 1);
}

TEST_CASE("live input: a note-on left in an overflowed ring, its note-off lost, is released too") {
  Rig r(16);
  r.in->publish(image({track(4, 1u)}));
  // An odd one first: the ring's last message is a note-on, its note-off is the first one lost.
  (void)r.ports->push(0, msg(0, 0xB0, 1, 0));
  for (int i = 0; i < 20; ++i) {
    (void)r.ports->push(0, msg(0, 0x90, 60, 100));
    (void)r.ports->push(0, msg(0, 0x80, 60, 0));
  }
  REQUIRE(r.ports->overflows(0) == 25);
  auto sounding = [](const std::vector<e::NoteEvent>& ev) {
    std::vector<uint32_t> on;
    for (const e::NoteEvent& x : ev) {
      if (x.kind == e::NoteEventKind::NoteOn) on.push_back(x.noteId);
      if (x.kind == e::NoteEventKind::NoteOff) std::erase(on, x.noteId);
    }
    return on.size();
  };
  auto ev = r.block(64, {4});
  CHECK(r.in->heldNotes() == 0);
  REQUIRE(ev[4].size() == 16);  // 8 notes, each with its end
  CHECK(sounding(ev[4]) == 0);
  // Played again, the port is as before.
  r.push(msg(0, 0x90, 62, 100));
  ev = r.block(64, {4});
  CHECK(r.in->heldNotes() == 1);
  r.push(msg(0, 0x80, 62, 0));
  (void)r.block(64, {4});
  CHECK(r.in->heldNotes() == 0);
}

TEST_CASE("live input: with a latency a note-on waits: an overflow or a panic in the block after it ends the note after it began") {
  for (const bool panic : {false, true}) {
    CAPTURE(panic);
    Rig q(16);
    q.in->publish(image({track(4, 1u)}));
    q.in->setLatency(256);
    RawMidi on = msg(0, 0x90, 60, 100);
    on.stamp = 1000000;
    q.push(on);
    std::vector<e::NoteEvent> all;
    auto run = [&](int64_t host) {
      auto got = q.block(64, {4}, host);
      all.insert(all.end(), got[4].begin(), got[4].end());
    };
    run(1000000);
    CHECK(q.in->heldNotes() == 1);
    CHECK(all.empty());  // not yet
    if (panic) q.in->requestPanic();
    else
      for (int i = 0; i < 17; ++i) (void)q.ports->push(0, msg(0, 0xB0, 1, static_cast<uint8_t>(i)));
    for (int k = 1; k < 8; ++k) run(1000000 + 64 * k);
    CHECK(q.in->heldNotes() == 0);
    REQUIRE(all.size() == 2);
    CHECK(all[0].kind == e::NoteEventKind::NoteOn);
    CHECK(all[1].kind == e::NoteEventKind::NoteOff);
  }
}

TEST_CASE("live input: stale events (rings filled while the device was stopped) release but never start notes") {
  Rig r;
  r.in->publish(image({track(0, 1u)}));
  LiveInput::Block b;
  b.frames = 64;
  b.hostTime = 1000;
  r.in->process(b);  // anchored: host 1000 = engine 0
  r.push(msg(0, 0x90, 60, 100, 1000 + 10));
  r.now = 64;
  r.block(64, {0}, 1064);
  CHECK(r.in->heldNotes() == 1);
  // Two seconds later (the device was stopped): a note-on and the note-off of the held note, both stamped long ago.
  r.push(msg(0, 0x90, 64, 100, 1000 + 200));
  r.push(msg(0, 0x80, 60, 0, 1000 + 300));
  r.now = 2 * 48000;
  auto ev = r.block(64, {0}, 1000 + 2 * 48000);
  REQUIRE(ev[0].size() == 1);
  CHECK(ev[0][0].kind == e::NoteEventKind::NoteOff);
  CHECK(ev[0][0].frame == 0);
  CHECK(r.in->heldNotes() == 0);
  CHECK(r.in->stats().droppedOns == 1);
}

TEST_CASE("live input: the computer keyboard source plays its own table; the record tap carries raw data") {
  Rig r;
  r.in->publish(image({track(7, 1u << e::kLiveKeyboard, 0, 0.0f, true)}));
  r.in->setRecording(true);
  r.push(msg(e::kLiveKeyboard, 0x90, e::keyboardKey(1, 4), 90));  // equave +1, step 4: E4 in this 12-TET table
  auto ev = r.block(64, {7});
  REQUIRE(ev[7].size() == 1);
  CHECK(ev[7][0].hz == doctest::Approx(659.2551f));
  e::LiveNoteRecord rec;
  REQUIRE(r.in->popRecord(rec));
  CHECK(rec.kind == e::LiveNoteRecord::Kind::On);
  CHECK(rec.slot == 7);
  CHECK(rec.velocity == 90.0f);
  CHECK(rec.raw.d1 == e::keyboardKey(1, 4));
  CHECK(rec.pitch.hz == ev[7][0].hz);
  CHECK(rec.songSample == -1);
  r.in->setRecording(false);
  r.push(msg(e::kLiveKeyboard, 0x80, e::keyboardKey(1, 4), 64));
  r.block(64, {7});
  CHECK_FALSE(r.in->popRecord(rec));  // off: nothing written
}

TEST_CASE("live input: 10k events/s for 60 s through 4 ports into 3 slots: no drop, no stuck note, RtScope-clean") {
  Rig r;
  r.in->publish(image({track(0, 0xFu), track(1, 0x3u), track(2, 0xCu, 1)}));
  std::mt19937 rng(42);
  constexpr uint32_t bs = 64;
  constexpr int kBlocks = static_cast<int>(60 * kSr / bs);
  const uint64_t violations0 = pq::alloc_trap::violationCount();
  std::map<uint32_t, std::set<uint32_t>> open;  // slot → sounding note ids
  uint64_t ons = 0, offs = 0, sent = 0;
  std::vector<std::vector<bool>> down(4, std::vector<bool>(128, false));
  double carry = 0.0;
  for (int blk = 0; blk < kBlocks; ++blk) {
    carry += 10000.0 * bs / kSr;
    for (; carry >= 1.0; carry -= 1.0) {
      const auto port = static_cast<uint8_t>(rng() % 4);
      const auto key = static_cast<uint8_t>(36 + rng() % 48);
      const uint32_t kind = rng() % 10;
      if (kind == 0) r.push(msg(port, 0xE0, 0, static_cast<uint8_t>(rng() % 128)));
      else if (down[port][key]) {
        r.push(msg(port, 0x80, key, 0));
        down[port][key] = false;
      } else {
        r.push(msg(port, 0x90, key, static_cast<uint8_t>(1 + rng() % 127)));
        down[port][key] = true;
      }
      ++sent;
    }
    auto ev = r.block(bs, {0, 1, 2});
    for (auto& [slot, list] : ev)
      for (const e::NoteEvent& n : list) {
        if (n.kind == e::NoteEventKind::NoteOn) {
          CHECK(open[slot].insert(n.noteId).second);
          ++ons;
        } else if (n.kind == e::NoteEventKind::NoteOff) {
          CHECK(open[slot].erase(n.noteId) == 1);
          ++offs;
        } else if (n.kind == e::NoteEventKind::Pitch) {
          CHECK(open[slot].count(n.noteId) == 1);
        }
      }
  }
  for (uint8_t p = 0; p < 4; ++p)  // release what is still down
    for (uint8_t k = 0; k < 128; ++k)
      if (down[p][k]) r.push(msg(p, 0x80, k, 0));
  for (auto& [slot, list] : r.block(bs, {0, 1, 2}))
    for (const e::NoteEvent& n : list)
      if (n.kind == e::NoteEventKind::NoteOff) {
        CHECK(open[slot].erase(n.noteId) == 1);
        ++offs;
      }
  r.block(bs, {});
  MESSAGE(sent << " messages, " << ons << " note-ons, " << offs << " note-offs");
  CHECK(sent >= 600000);
  CHECK(ons == offs);
  for (auto& [slot, ids] : open) CHECK(ids.empty());
  CHECK(r.in->heldNotes() == 0);
  CHECK(r.in->idle());
  CHECK(r.in->stats().droppedOns == 0);
  for (uint32_t p = 0; p < 4; ++p) CHECK(r.ports->overflows(p) == 0);
  CHECK(pq::alloc_trap::violationCount() == violations0);
}

TEST_CASE("live input: a producer thread at 10k events/s while the audio side runs (SPSC, nothing lost)") {
  Rig r;
  r.in->publish(image({track(0, 1u)}));
  std::atomic<bool> stop{false};
  std::atomic<uint64_t> pushed{0};
  std::thread producer([&] {
    bool on = true;
    while (!stop.load()) {
      for (int i = 0; i < 10; ++i) {
        while (!r.ports->push(0, msg(0, on ? 0x90 : 0x80, 60, 100)))
          if (stop.load()) return;
        on = !on;
        pushed.fetch_add(1);
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  });
  uint64_t ons = 0, offs = 0;
  const auto t0 = std::chrono::steady_clock::now();
  while (std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(500)) {
    for (auto& [slot, list] : r.block(64, {0}))
      for (const e::NoteEvent& n : list) (n.kind == e::NoteEventKind::NoteOn ? ons : offs) += 1;
    std::this_thread::sleep_for(std::chrono::microseconds(500));
  }
  stop = true;
  producer.join();
  for (int i = 0; i < 4; ++i)
    for (auto& [slot, list] : r.block(64, {0}))
      for (const e::NoteEvent& n : list) (n.kind == e::NoteEventKind::NoteOn ? ons : offs) += 1;
  CHECK(ons + offs == pushed.load());
  CHECK(ons - offs <= 1);
  CHECK(r.in->stats().messages == pushed.load());
}

TEST_CASE("live input: Engine merges live notes into the slot after the timeline and auditions") {
  e::EngineConfig ec;
  ec.sampleRate = kSr;
  ec.blockFrames = 64;
  ec.maxSlots = 8;
  ec.sleepAfterMs = 10.0f;
  ec.live.clockHz = kSr;
  auto eng = e::Engine::create(ec);
  REQUIRE(eng.ok());
  e::Engine& en = **eng;
  en.liveInput().publish(image({track(2, 1u)}));
  e::ProjectConfig pc = en.projectConfig();
  REQUIRE(pc.eventSources.size() == 8);
  float l[64], rr[64];
  float* outs[2] = {l, rr};
  auto run = [&](int64_t hostTime) {
    pq::RtScope rt;
    e::AudioBlock b{nullptr, 0, outs, 2, 64, 0, hostTime, 0};
    en.process(b);
  };
  run(0);
  REQUIRE(en.audition(2, 330.0f, 100.0f, 48000));
  REQUIRE(en.liveInput().ports().push(0, msg(0, 0x90, 69, 127)));
  run(0);
  e::EventBuffer buf(64);
  {
    pq::RtScope rt;
    pc.eventSources[2].fn(pc.eventSources[2].user, en.time() - 64, 64, buf);
  }
  REQUIRE(buf.size() == 2);
  CHECK(buf.list().events[0].hz == 330.0f);  // the audition first
  CHECK(buf.list().events[1].hz == doctest::Approx(440.0f));
  CHECK(buf.list().events[1].noteId >= 0xE0000000u);
  // A held live note keeps the input busy (the idle gate's quiet needs live input idle).
  for (int i = 0; i < 4; ++i) run(0);
  CHECK(en.liveInput().heldNotes() == 1);
  CHECK_FALSE(en.liveInput().idle());
  // The device stops while a listening track's note is held: it ends in the track's capture ring there.
  auto ring = std::make_shared<e::CaptureRing>(8);
  auto t = track(3, 1u);
  t.capture = ring;
  en.liveInput().publish(image({t}));
  run(0);
  REQUIRE(en.liveInput().ports().push(0, msg(0, 0x90, 72, 100)));
  run(0);
  run(0);
  en.audioOffline();
  std::vector<e::CapturedNote> got;
  ring->read(0, got);
  REQUIRE(got.size() == 1);
  CHECK(got[0].endTime == en.time());
  CHECK(got[0].engineTime == en.time() - 128);
}

TEST_CASE("live input: BlockAdapter hands each engine block its callback's host time and output offset") {
  struct Seen {
    std::vector<std::pair<int64_t, int32_t>> v;
  } seen;
  e::BlockAdapter direct, fifo;
  auto cb = e::AudioCallback{[](void* u, const e::AudioBlock& b) noexcept {
                               static_cast<Seen*>(u)->v.emplace_back(b.hostTime, b.hostOffset);
                               for (uint32_t c = 0; c < b.numOut; ++c) std::fill(b.out[c], b.out[c] + b.frames, 0.0f);
                             },
                             &seen};
  REQUIRE(direct.prepare(cb, 0, 1, 32, 128));
  std::vector<float> o(128);
  float* op[1] = {o.data()};
  direct.process(e::AudioBlock{nullptr, 0, op, 1, 128, 0, 777, 0});
  REQUIRE(seen.v.size() == 4);
  for (int i = 0; i < 4; ++i) CHECK(seen.v[i] == std::pair<int64_t, int32_t>{777, 32 * i});
  seen.v.clear();
  REQUIRE(fifo.prepare(cb, 0, 1, 32, 48));
  fifo.process(e::AudioBlock{nullptr, 0, op, 1, 48, 0, 900, 0});
  REQUIRE(seen.v.size() == 1);
  CHECK(seen.v[0] == std::pair<int64_t, int32_t>{900, 32});  // its output plays from device frame 32 on
}

TEST_CASE("live input: an idle block costs a load, not a ring scan (CPU)") {
  Rig r;
  r.in->publish(image({track(0, 0xFFFFu), track(1, 0x1FFFFu)}));
  LiveInput::Block b;
  b.frames = 64;
  constexpr int kBlocks = 1'000'000;
  const auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < kBlocks; ++i) {
    b.start = static_cast<int64_t>(i) * 64;
    b.hostTime = 1000 + b.start;
    r.in->process(b);
  }
  const double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / kBlocks;
  MESSAGE("idle LiveInput::process: " << ns << " ns per block (17 sources, 2 routed tracks)");
  CHECK(ns < 500.0);  // loose (a shared, loaded machine); the target is <= 20 ns optimised
  CHECK(r.in->stats().messages == 0);
}

// T6.9: Capture MIDI's ring, written by the audio thread (RtScope: no allocation on the capture-write path).
TEST_CASE("live input: capture rings keep every note a listening track plays, always (RtScope on the write path)") {
  Rig r;
  auto ring = std::make_shared<e::CaptureRing>(8);
  auto t = track(3, 1u);
  t.capture = ring;
  r.in->publish(image({t, track(4, 1u)}));  // slot 4 listens too, without a ring
  r.push(msg(0, 0x90, 64, 100));
  r.block(64, {3, 4});  // RtScope inside
  {
    // While the transport runs: the note-on's song sample (block-accurate, as the record tap's).
    e::LiveInput::Block b;
    b.start = r.now;
    b.frames = 64;
    b.playing = true;
    b.songSample = 1000;
    r.push(msg(0, 0x91, 67, 80));
    r.push(msg(0, 0x80, 64, 30));  // ends the first note
    pq::RtScope rt;
    r.in->process(b);
  }
  r.now += 64;
  CHECK(r.in->engineNow() == 128);
  std::vector<e::CapturedNote> got;
  ring->read(0, got);
  REQUIRE(got.size() == 2);
  CHECK(got[0].seq == 0);
  CHECK(got[0].engineTime == 0);
  CHECK(got[0].songSample == -1);  // stopped
  CHECK(got[0].endTime == 64);
  CHECK(got[0].release == doctest::Approx(30.0f));
  CHECK(got[0].velocity == 100.0f);
  CHECK(got[0].id == pitchOf(64).id);
  CHECK(got[0].raw.d1 == 64);
  CHECK(got[1].engineTime == 64);
  CHECK(got[1].songSample == 1000);
  CHECK(got[1].endTime == e::kCaptureOpen);  // still held
  CHECK(got[1].raw.status == 0x91);
  CHECK(ring->written() == 2);
  // Read from a mark: only what came after.
  got.clear();
  ring->read(1, got);
  REQUIRE(got.size() == 1);
  CHECK(got[0].seq == 1);
  // The track stops listening while its note is held: the note ends in the ring at that block (M6 review L2: never
  // left open, which a later Capture would stretch to "now"); its note-off no longer reaches the ring (the image that
  // kept it alive may be freed), and nothing breaks.
  r.in->publish(image({track(4, 1u)}));
  const int64_t unrouted = r.now;
  r.block(64, {3, 4});
  r.push(msg(0, 0x81, 67, 0));
  r.block(64, {3, 4});
  r.in->collect(false);
  got.clear();
  ring->read(1, got);
  REQUIRE(got.size() == 1);
  CHECK(got[0].endTime == unrouted);
  // Overwrite: a ring of 8 keeps the last 8 notes.
  r.in->publish(image({t}));
  for (int i = 0; i < 12; ++i) {
    r.push(msg(0, 0x90, static_cast<uint8_t>(40 + i), 90));
    r.push(msg(0, 0x80, static_cast<uint8_t>(40 + i), 90));
    r.block(64, {3});
  }
  got.clear();
  ring->read(0, got);
  REQUIRE(got.size() == 8);
  CHECK(got.front().seq == ring->written() - 8);
  CHECK(got.back().raw.d1 == 51);
  for (const e::CapturedNote& n : got) CHECK(n.endTime == n.engineTime + 1);  // on and off in one block: 1 frame long
}

TEST_CASE("live input: the audio stops while a key is held — its note ends in the capture ring there and lets go of it (the "
          "ring may be freed at once, with its track); the key is still held when the audio runs again") {
  Rig r;
  auto ring = std::make_shared<e::CaptureRing>(8);
  auto t = track(3, 1u);
  t.capture = ring;
  r.in->publish(image({t}));
  r.push(msg(0, 0x90, 64, 100));
  r.block(64, {3});
  REQUIRE(r.in->heldNotes() == 1);
  const int64_t stopped = r.now;
  r.in->audioOffline(stopped);
  std::vector<e::CapturedNote> got;
  ring->read(0, got);
  REQUIRE(got.size() == 1);
  CHECK(got[0].endTime == stopped);
  // Its track is deleted and the app collects with the audio stopped: nothing keeps the ring.
  const std::weak_ptr<e::CaptureRing> gone = ring;
  ring.reset();
  t.capture.reset();
  r.in->publish(image({track(4, 1u)}));
  r.in->collect(true);
  CHECK(gone.expired());
  r.block(64, {3, 4});
  CHECK(r.in->heldNotes() == 1);
  r.push(msg(0, 0x80, 64, 0));
  r.block(64, {3, 4});
  CHECK(r.in->heldNotes() == 0);
}

TEST_CASE("live input: a capture ring read while the audio side writes keeps only whole notes") {
  e::CaptureRing ring(64);
  std::atomic<bool> stop{false};
  std::thread writer([&] {
    RawMidi m;
    for (int64_t i = 0; !stop.load(std::memory_order_relaxed); ++i) {
      m.d1 = static_cast<uint8_t>(i & 127);
      m.stamp = i;
      const uint64_t q = ring.begin(i, i * 2, 1.0f, 0.0f, pq::tuning::PitchId::fromCents(static_cast<double>(i)), m);
      ring.end(q, i + 5, 0.0f);
    }
  });
  for (int k = 0; k < 2000; ++k) {
    std::vector<e::CapturedNote> got;
    ring.read(0, got);
    for (const e::CapturedNote& n : got) {
      REQUIRE(n.engineTime == static_cast<int64_t>(n.seq));
      REQUIRE(n.songSample == 2 * n.engineTime);
      REQUIRE(n.raw.stamp == n.engineTime);
      REQUIRE(n.id.cents() == static_cast<double>(n.engineTime));
      REQUIRE((n.endTime == e::kCaptureOpen || n.endTime == n.engineTime + 5));
    }
  }
  stop = true;
  writer.join();
}

// M6 review L1 (probe_input_ids §4): a port's bend outlives neither the port nor a Reset All Controllers.
TEST_CASE("live input: a closed port (All Notes Off + Reset All Controllers), an overflow or CC 121 centres the bend") {
  Rig r(64);
  e::LiveRouteDesc d;
  d.tracks = {track(1, 1u)};
  d.bendSemitones[0] = 2.0f;
  auto img = e::LiveRouteImage::build(d);
  REQUIRE(img.ok());
  r.in->publish(std::move(img.value()));
  // Device A: the wheel at full +200 cents, then unplugged (MidiInputService::close: CC 123 and CC 121 per channel).
  r.push(msg(0, 0xE0, 127, 127));
  (void)r.block(64, {1});
  for (uint8_t ch = 0; ch < 16; ++ch) {
    r.push(msg(0, static_cast<uint8_t>(0xB0 | ch), 123, 0));
    r.push(msg(0, static_cast<uint8_t>(0xB0 | ch), 121, 0));
  }
  (void)r.block(64, {1});
  // Device B at the same index: its first A4 is unbent (it was 493.9 Hz).
  r.push(msg(0, 0x90, 69, 100));
  auto ev = r.block(64, {1});
  REQUIRE(ev[1].size() == 1);
  CHECK(ev[1][0].hz == doctest::Approx(440.0f));
  // CC 121 while a note is held under a bend: the note glides back to its key, the next note-on is unbent.
  r.push(msg(0, 0xE0, 0, 0x60));
  (void)r.block(64, {1});
  r.push(msg(0, 0xB0, 121, 0));
  ev = r.block(64, {1});
  REQUIRE(ev[1].size() == 1);
  CHECK(ev[1][0].kind == e::NoteEventKind::Pitch);
  CHECK(ev[1][0].hz == doctest::Approx(440.0f));
  r.push(msg(0, 0x80, 69, 0));
  // An overflow (messages lost: the wheel's state is unknown) releases the port's notes and centres its wheel.
  r.push(msg(0, 0xE0, 0, 0x60));
  (void)r.block(64, {1});
  for (int i = 0; i < 100; ++i) (void)r.ports->push(0, msg(0, 0xB0, 1, static_cast<uint8_t>(i)));
  REQUIRE(r.ports->overflows(0) > 0);
  (void)r.block(64, {1});
  r.push(msg(0, 0x90, 57, 100));
  ev = r.block(64, {1});
  REQUIRE(ev[1].size() == 1);
  CHECK(ev[1][0].hz == doctest::Approx(220.0f));
}

// M6 review L16: transport.panic reaches the engine as Engine::panic.
TEST_CASE("live input: Engine::panic sends AllNotesOff to every slot, releases held live notes, centres every bend") {
  e::EngineConfig ec;
  ec.sampleRate = kSr;
  ec.blockFrames = 64;
  ec.maxSlots = 4;
  ec.sleepAfterMs = 10.0f;
  ec.live.clockHz = kSr;
  auto eng = e::Engine::create(ec);
  REQUIRE(eng.ok());
  e::Engine& en = **eng;
  en.liveInput().publish(image({track(2, 1u)}));
  e::ProjectConfig pc = en.projectConfig();
  float l[64], rr[64];
  float* outs[2] = {l, rr};
  auto run = [&] {
    pq::RtScope rt;
    e::AudioBlock b{nullptr, 0, outs, 2, 64, 0, 0, 0};
    en.process(b);
  };
  auto events = [&](uint32_t slot) {
    e::EventBuffer buf(64);
    {
      pq::RtScope rt;
      pc.eventSources[slot].fn(pc.eventSources[slot].user, en.time() - 64, 64, buf);
    }
    return std::vector<e::NoteEvent>(buf.list().events, buf.list().events + buf.size());
  };
  REQUIRE(en.liveInput().ports().push(0, msg(0, 0xE0, 0, 0x60)));  // a bend
  REQUIRE(en.liveInput().ports().push(0, msg(0, 0x90, 69, 127)));  // a held note (a stuck one, say)
  run();
  REQUIRE(events(2).size() == 1);
  CHECK(en.liveInput().heldNotes() == 1);
  en.panic();
  run();
  CHECK(en.stats().panics == 1);
  CHECK(en.liveInput().heldNotes() == 0);
  for (uint32_t s = 0; s < 4; ++s) {
    CAPTURE(s);
    const std::vector<e::NoteEvent> ev = events(s);
    REQUIRE_FALSE(ev.empty());
    CHECK(ev[0].kind == e::NoteEventKind::AllNotesOff);
    CHECK(ev[0].frame == 0);
    if (s == 2) {  // the held live note's own note-off too
      REQUIRE(ev.size() == 2);
      CHECK(ev[1].kind == e::NoteEventKind::NoteOff);
    }
  }
  // One block only; the bend is centred: the next A4 is unbent.
  REQUIRE(en.liveInput().ports().push(0, msg(0, 0x90, 69, 127)));
  run();
  const std::vector<e::NoteEvent> ev = events(2);
  REQUIRE(ev.size() == 1);
  CHECK(ev[0].kind == e::NoteEventKind::NoteOn);
  CHECK(ev[0].hz == doctest::Approx(440.0f));
  CHECK(events(1).empty());
}

// ---- VP.9: control mappings --------------------------------------------------------------------------------------

namespace {

e::LiveControlDesc controlDesc(uint32_t sources, uint8_t channel, e::ControlSource kind, uint8_t number, uint32_t param,
                               e::ControlTakeover takeover, float start, uint32_t tag) {
  e::LiveControlDesc c;
  c.sources = sources;
  c.channel = channel;
  c.kind = kind;
  c.number = number;
  c.param = param;
  c.takeover = takeover;
  c.tag = tag;
  c.state = std::make_shared<e::ControlState>();
  c.state->external.store(start);
  c.state->gen.store(1);
  return c;
}

std::unique_ptr<const e::LiveRouteImage> controlImage(std::vector<e::LiveControlDesc> controls) {
  e::LiveRouteDesc d;
  d.controls = std::move(controls);
  auto r = e::LiveRouteImage::build(d);
  REQUIRE(r.ok());
  return std::move(r.value());
}

// The block's writes as (param → value).
std::map<uint32_t, float> writesOf(const LiveInput& in) {
  std::map<uint32_t, float> m;
  for (const LiveInput::ParamWrite& w : in.controlWrites()) m[w.index] = w.value;
  return m;
}

}  // namespace

TEST_CASE("live input: control mappings write their param, by port / channel / kind; feedback for the UI (RtScope)") {
  Rig r;
  auto cc = controlDesc(1u << 1, 3, e::ControlSource::Cc, 21, 7, e::ControlTakeover::None, 0.0f, 11);
  cc.min = 0.2f;
  cc.max = 0.6f;
  auto bend = controlDesc(1u, 0, e::ControlSource::PitchBend, 0, 8, e::ControlTakeover::None, 0.0f, 12);
  auto press = controlDesc(1u, 0, e::ControlSource::ChannelPressure, 0, 9, e::ControlTakeover::None, 0.0f, 13);
  auto note = controlDesc(1u, 0, e::ControlSource::NoteVelocity, 36, 10, e::ControlTakeover::None, 0.0f, 14);
  auto curved = controlDesc(1u, 0, e::ControlSource::Cc, 22, 11, e::ControlTakeover::None, 0.0f, 15);
  curved.curved = true;
  curved.curve = pq::dsp::curvePreset(pq::dsp::CurvePreset::Linear, 100.0, 300.0);  // position → 100 … 300
  auto unslotted = controlDesc(1u, 0, e::ControlSource::Cc, 23, e::kNoControlParam, e::ControlTakeover::None, 0.0f, 16);
  r.in->publish(controlImage({cc, bend, press, note, curved, unslotted}));

  r.push(msg(1, 0xB2, 21, 127));  // port 1, channel 3, CC 21 at full: max
  r.push(msg(0, 0xB2, 21, 127));  // port 0: not this mapping's source
  r.push(msg(1, 0xB0, 21, 0));    // channel 1: not its channel
  r.block(64, {});
  auto w = writesOf(*r.in);
  REQUIRE(w.size() == 1);
  CHECK(w[7] == doctest::Approx(0.6f));
  e::ControlFeedback fb;
  REQUIRE(r.in->popControl(fb));
  CHECK(fb.tag == 11);
  CHECK(fb.position == doctest::Approx(0.6f));
  CHECK_FALSE(r.in->popControl(fb));

  r.push(msg(1, 0xB2, 21, 0));    // the same block: the last value of the param wins
  r.push(msg(1, 0xB2, 21, 64));
  r.push(msg(0, 0xE5, 0x7F, 0x7F));  // the wheel at its top (any channel)
  r.push(msg(0, 0xD0, 32, 0));    // pressure 32
  r.push(msg(0, 0x90, 36, 100));  // key 36, velocity 100 (the note-off does nothing)
  r.push(msg(0, 0x80, 36, 0));
  r.push(msg(0, 0xB0, 22, 127));  // the undriven control: its curve's value at the position
  r.push(msg(0, 0xB0, 23, 127));  // no slot: only the feedback
  r.block(64, {});
  w = writesOf(*r.in);
  CHECK(w.size() == 5);
  CHECK(w[7] == doctest::Approx(0.2f + 0.4f * 64.0f / 127.0f));
  CHECK(w[8] == doctest::Approx(1.0f));
  CHECK(w[9] == doctest::Approx(32.0f / 127.0f));
  CHECK(w[10] == doctest::Approx(100.0f / 127.0f));
  CHECK(w[11] == doctest::Approx(300.0f));
  std::map<uint32_t, float> fbPos;
  uint32_t n = 0;
  while (r.in->popControl(fb)) {
    fbPos[fb.tag] = fb.position;
    ++n;
  }
  CHECK(n == 6);  // VP.13b (L11): one per mapping per block (CC 21's newest), bend, pressure, note, CC 22, CC 23
  CHECK(fbPos[16] == doctest::Approx(1.0f));
  CHECK(fbPos[15] == doctest::Approx(1.0f));
  // An idle block writes nothing; the keyboard source never maps.
  r.block(64, {});
  CHECK(r.in->controlWrites().empty());
  CHECK(r.in->stats().controls == 8);
}

TEST_CASE("live input: control takeover: Pickup waits for the controller, Scale converges, a move elsewhere re-arms") {
  Rig r;
  auto pick = controlDesc(1u, 0, e::ControlSource::Cc, 1, 0, e::ControlTakeover::Pickup, 0.5f, 1);
  auto scale = controlDesc(1u, 0, e::ControlSource::Cc, 2, 1, e::ControlTakeover::Scale, 0.5f, 2);
  std::shared_ptr<e::ControlState> pickState = pick.state;
  r.in->publish(controlImage({pick, scale}));
  auto send = [&](uint8_t cc, uint8_t v) {
    r.push(msg(0, 0xB0, cc, v));
    r.block(32, {});
    const auto w = writesOf(*r.in);
    const uint32_t param = cc == 1 ? 0u : 1u;
    return w.count(param) ? std::optional<float>(w.at(param)) : std::nullopt;
  };
  // Pickup: below the param (0.5) nothing moves until the controller reaches it; then it follows.
  CHECK_FALSE(send(1, 10).has_value());
  CHECK_FALSE(send(1, 40).has_value());
  const auto picked = send(1, 70);  // crossed 0.5 between 40 and 70
  REQUIRE(picked.has_value());
  CHECK(*picked == doctest::Approx(70.0f / 127.0f));
  CHECK(send(1, 20).value() == doctest::Approx(20.0f / 127.0f));
  // The param moved elsewhere (the UI): the controller has to pick it up again.
  pickState->external.store(0.9f);
  pickState->gen.fetch_add(1);
  CHECK_FALSE(send(1, 30).has_value());
  CHECK_FALSE(send(1, 100).has_value());
  CHECK(send(1, 117).value() == doctest::Approx(117.0f / 127.0f));  // crossed 0.9 between 100 and 117: picked
  // Scale: the first value only places the controller; moving up from 0.25 covers what is left above the param (0.5)
  // in proportion; at the top both meet; then they move together.
  CHECK_FALSE(send(2, 32).has_value());
  const float last = 32.0f / 127.0f, x = 64.0f / 127.0f;
  CHECK(send(2, 64).value() == doctest::Approx(0.5f + (x - last) * 0.5f / (1.0f - last)));
  CHECK(send(2, 127).value() == doctest::Approx(1.0f));
  CHECK(send(2, 0).value() == doctest::Approx(0.0f));
  CHECK(send(2, 64).value() == doctest::Approx(64.0f / 127.0f));
}

// ---- VP.10: MPE ----------------------------------------------------------------------------------------------------

namespace {

// An MPE Configuration Message: RPN 6 = `members` on channel index `ch` (0: the lower zone, 15: the upper).
void pushMcm(Rig& r, uint8_t port, uint8_t ch, uint8_t members) {
  r.push(msg(port, static_cast<uint8_t>(0xB0 | ch), 101, 0));
  r.push(msg(port, static_cast<uint8_t>(0xB0 | ch), 100, 6));
  r.push(msg(port, static_cast<uint8_t>(0xB0 | ch), 6, members));
}
// RPN 0 (pitch bend range) on channel index `ch`.
void pushBendRange(Rig& r, uint8_t port, uint8_t ch, uint8_t semis, uint8_t cents = 0) {
  r.push(msg(port, static_cast<uint8_t>(0xB0 | ch), 101, 0));
  r.push(msg(port, static_cast<uint8_t>(0xB0 | ch), 100, 0));
  r.push(msg(port, static_cast<uint8_t>(0xB0 | ch), 6, semis));
  if (cents != 0) r.push(msg(port, static_cast<uint8_t>(0xB0 | ch), 38, cents));
}
// The wheel of channel index `ch` at `pos` (-1 … 1, 14-bit).
RawMidi wheel(uint8_t port, uint8_t ch, double pos) {
  const int32_t v = std::clamp(static_cast<int32_t>(std::lround(8192.0 + pos * 8192.0)), 0, 16383);
  return msg(port, static_cast<uint8_t>(0xE0 | ch), static_cast<uint8_t>(v & 127), static_cast<uint8_t>(v >> 7));
}
std::unique_ptr<const e::LiveRouteImage> mpeImage(std::vector<e::LiveTrackDesc> tracks, e::LiveMpe mode,
                                                  uint32_t serial = 0, float bendSemitones = 2.0f,
                                                  std::vector<e::LiveControlDesc> controls = {}) {
  e::LiveRouteDesc d;
  d.tracks = std::move(tracks);
  d.controls = std::move(controls);
  d.mpe.fill(mode);
  d.portSerial.fill(serial);
  d.bendSemitones.fill(bendSemitones);
  auto r = e::LiveRouteImage::build(d);
  REQUIRE(r.ok());
  return std::move(r.value());
}
double centsOf(double hz, double ref) { return 1200.0 * std::log2(hz / ref); }

}  // namespace

TEST_CASE("live input (VP.10): MPE zones from the MCM (Auto), the port's mode (On / Off), RPN 0 ranges, reset on a new port") {
  Rig r;
  r.in->publish(mpeImage({track(1, 1u)}, e::LiveMpe::Auto));
  r.block(64, {1});
  CHECK(r.in->mpeZones(0) == e::MpeZones{0, 0});  // Auto: no zones before an MCM
  pushMcm(r, 0, 0, 15);
  r.block(64, {1});
  CHECK(r.in->mpeZones(0) == e::MpeZones{15, 0});
  CHECK(r.in->mpeZones(1) == e::MpeZones{0, 0});  // per port
  pushMcm(r, 0, 15, 3);                           // an upper zone shrinks the lower one
  r.block(64, {1});
  CHECK(r.in->mpeZones(0) == e::MpeZones{11, 3});
  pushMcm(r, 0, 0, 0);  // the lower zone removed
  r.block(64, {1});
  CHECK(r.in->mpeZones(0) == e::MpeZones{0, 3});
  CHECK(r.in->stats().mpeConfigs == 3);
  pushMcm(r, 0, 3, 7);  // RPN 6 on another channel is no MCM
  r.block(64, {1});
  CHECK(r.in->mpeZones(0) == e::MpeZones{0, 3});

  // Off: an MCM is ignored. On: the lower zone with 15 members from the start (and a new port index owner resets).
  r.in->publish(mpeImage({track(1, 1u)}, e::LiveMpe::Off));
  pushMcm(r, 0, 0, 15);
  r.block(64, {1});
  CHECK(r.in->mpeZones(0) == e::MpeZones{0, 0});
  r.in->publish(mpeImage({track(1, 1u)}, e::LiveMpe::On));
  r.block(64, {1});
  CHECK(r.in->mpeZones(0) == e::MpeZones{15, 0});
  CHECK(r.in->mpeZones(e::kLiveKeyboard) == e::MpeZones{0, 0});  // the computer keyboard never
  pushMcm(r, 0, 0, 5);
  r.block(64, {1});
  CHECK(r.in->mpeZones(0) == e::MpeZones{5, 0});
  r.in->publish(mpeImage({track(1, 1u)}, e::LiveMpe::On));  // the same mode and port: the zones stay
  r.block(64, {1});
  CHECK(r.in->mpeZones(0) == e::MpeZones{5, 0});
  r.in->publish(mpeImage({track(1, 1u)}, e::LiveMpe::On, 1));  // another device on the index
  r.block(64, {1});
  CHECK(r.in->mpeZones(0) == e::MpeZones{15, 0});

  // Member range: 48 semitones by default; RPN 0 on a member sets every member's, on the master the master's.
  r.push(msg(0, 0x91, 69, 100));  // member channel 2
  r.push(wheel(0, 1, 0.5));
  auto ev = r.block(64, {1});
  REQUIRE(ev[1].size() == 2);
  CHECK(centsOf(ev[1][1].hz, 440.0) == doctest::Approx(2400.0).epsilon(1e-4));
  pushBendRange(r, 0, 5, 24, 50);  // on member channel 6: 24 semitones 50 cents for every member
  r.push(wheel(0, 1, 0.25));
  ev = r.block(64, {1});
  REQUIRE(ev[1].size() == 1);
  CHECK(centsOf(ev[1][0].hz, 440.0) == doctest::Approx(0.25 * 2450.0).epsilon(1e-4));
  pushBendRange(r, 0, 0, 12);  // the master's range
  r.push(wheel(0, 0, 0.5));    // the master wheel adds to the member's
  ev = r.block(64, {1});
  REQUIRE(ev[1].size() == 1);
  CHECK(centsOf(ev[1][0].hz, 440.0) == doctest::Approx(0.25 * 2450.0 + 600.0).epsilon(1e-4));
}

TEST_CASE("live input (VP.10): MPE member bends move only their channel's note; the master bend moves the zone (RtScope)") {
  for (const bool hz : {false, true}) {
    CAPTURE(hz);
    Rig r;
    e::LiveTrackDesc t = track(1, 1u);
    if (hz)  // Hz input: every key a frozen Cents identity (a raw pitch: never retuned while held)
      for (LivePitch& p : t.keys) {
        p.id = pq::tuning::PitchId::fromCents(1200.0 * std::log2(p.hz / 261.6255653));
        p.degree = p.equave = p.noteDegree = std::numeric_limits<float>::quiet_NaN();
      }
    r.in->publish(mpeImage({t}, e::LiveMpe::Auto));
    r.in->setRecording(true);
    pushMcm(r, 0, 0, 15);
    r.push(msg(0, 0x91, 69, 100));  // A4 on member channel 2
    r.push(msg(0, 0x92, 64, 100));  // E4 on member channel 3
    r.push(msg(0, 0x95, 69, 100));  // A4 again, on channel 6 (a second voice of the same key)
    auto ev = r.block(64, {1});
    REQUIRE(ev[1].size() == 3);
    const uint32_t a = ev[1][0].noteId, e4 = ev[1][1].noteId, a2 = ev[1][2].noteId;
    // A bend AFTER the note-on on channel 2 moves only that note (+100 cents of 48 semitones).
    r.push(wheel(0, 1, 100.0 / 4800.0));
    ev = r.block(64, {1});
    REQUIRE(ev[1].size() == 1);
    CHECK(ev[1][0].kind == e::NoteEventKind::Pitch);
    CHECK(ev[1][0].noteId == a);
    CHECK(centsOf(ev[1][0].hz, 440.0) == doctest::Approx(100.0).epsilon(2e-3));
    r.push(wheel(0, 2, -200.0 / 4800.0));  // channel 3 down 200 cents: E4 only
    ev = r.block(64, {1});
    REQUIRE(ev[1].size() == 1);
    CHECK(ev[1][0].noteId == e4);
    CHECK(centsOf(ev[1][0].hz, 329.6276) == doctest::Approx(-200.0).epsilon(2e-3));
    // The master channel's bend (2 semitones: the port's range) moves every note of the zone, on top of its own.
    r.push(wheel(0, 0, 0.5));
    ev = r.block(64, {1});
    REQUIRE(ev[1].size() == 3);
    std::map<uint32_t, double> cents;
    for (const e::NoteEvent& x : ev[1]) cents[x.noteId] = centsOf(x.hz, x.noteId == e4 ? 329.6276 : 440.0);
    CHECK(cents[a] == doctest::Approx(200.0).epsilon(2e-3));
    CHECK(cents[e4] == doctest::Approx(-100.0).epsilon(2e-3));
    CHECK(cents[a2] == doctest::Approx(100.0).epsilon(2e-3));
    // A note-on on a bent member starts at its whole bend.
    r.push(msg(0, 0x91, 57, 100));
    ev = r.block(64, {1});
    REQUIRE(ev[1].size() == 1);
    CHECK(centsOf(ev[1][0].hz, 220.0) == doctest::Approx(200.0).epsilon(2e-3));
    // The record tap: On records carry the whole bend at the note-on, Bend records every movement of each note.
    std::vector<e::LiveNoteRecord> recs;
    e::LiveNoteRecord rec;
    while (r.in->popRecord(rec)) recs.push_back(rec);
    REQUIRE(recs.size() == 3 + 1 + 1 + 3 + 1);
    CHECK(recs[3].kind == e::LiveNoteRecord::Kind::Bend);
    CHECK(recs[3].raw.status == 0xE1);
    CHECK(recs[3].raw.d1 == 69);
    CHECK(recs[3].bendCents == doctest::Approx(100.0f).epsilon(2e-3));
    CHECK(recs[8].kind == e::LiveNoteRecord::Kind::On);
    CHECK(recs[8].bendCents == doctest::Approx(200.0f).epsilon(2e-3));
  }
}

TEST_CASE("live input (VP.10): without MPE nothing changes: the port's range, RPN 0 ignored, a channel's bend is its own") {
  Rig r;
  r.in->publish(mpeImage({track(1, 1u)}, e::LiveMpe::Auto, 0, 2.0f));
  r.push(msg(0, 0x90, 69, 100));
  r.push(msg(0, 0x91, 64, 100));
  pushBendRange(r, 0, 0, 48);  // ignored outside an MPE zone
  r.push(wheel(0, 0, 0.5));
  auto ev = r.block(64, {1});
  REQUIRE(ev[1].size() == 3);
  CHECK(ev[1][2].kind == e::NoteEventKind::Pitch);
  CHECK(ev[1][2].noteId == ev[1][0].noteId);
  CHECK(centsOf(ev[1][2].hz, 440.0) == doctest::Approx(100.0).epsilon(2e-3));
  CHECK(r.in->mpeZones(0) == e::MpeZones{0, 0});
}

TEST_CASE("live input (VP.10): on an MPE member channel bend / pressure / CC 74 move only mappings naming that channel") {
  Rig r;
  auto anyBend = controlDesc(1u, 0, e::ControlSource::PitchBend, 0, 1, e::ControlTakeover::None, 0.0f, 1);
  auto any74 = controlDesc(1u, 0, e::ControlSource::Cc, 74, 2, e::ControlTakeover::None, 0.0f, 2);
  auto ch3_74 = controlDesc(1u, 3, e::ControlSource::Cc, 74, 3, e::ControlTakeover::None, 0.0f, 3);
  auto anyPress = controlDesc(1u, 0, e::ControlSource::ChannelPressure, 0, 4, e::ControlTakeover::None, 0.0f, 4);
  auto any1 = controlDesc(1u, 0, e::ControlSource::Cc, 1, 5, e::ControlTakeover::None, 0.0f, 5);
  r.in->publish(mpeImage({track(1, 1u)}, e::LiveMpe::On, 0, 2.0f, {anyBend, any74, ch3_74, anyPress, any1}));
  r.block(64, {1});
  r.push(wheel(0, 2, 1.0));       // member channel 3
  r.push(msg(0, 0xB2, 74, 127));  // CC 74 on it: only the channel-3 mapping
  r.push(msg(0, 0xD2, 100, 0));   // pressure on it: none
  r.push(msg(0, 0xB2, 1, 127));   // CC 1 maps as anywhere
  r.block(64, {1});
  auto w = writesOf(*r.in);
  CHECK(w.size() == 2);
  CHECK(w.count(3) == 1);
  CHECK(w.count(5) == 1);
  r.push(wheel(0, 0, 1.0));  // the master channel is no member: maps as before
  r.push(msg(0, 0xB0, 74, 127));
  r.push(msg(0, 0xD0, 100, 0));
  r.block(64, {1});
  w = writesOf(*r.in);
  CHECK(w.size() == 3);
  CHECK(w.count(1) == 1);
  CHECK(w.count(2) == 1);
  CHECK(w.count(4) == 1);
}

// ---- VP.10b: per-note pressure / timbre ---------------------------------------------------------------------------

TEST_CASE("live input (VP.10b): MPE pressure / CC 74 per member channel, start values, reset at release; poly AT (RtScope)") {
  Rig r;
  auto cap = std::make_shared<e::CaptureRing>(64);
  e::LiveTrackDesc t = track(1, 1u);
  t.capture = cap;
  r.in->publish(mpeImage({t}, e::LiveMpe::On));
  r.in->setRecording(true);
  const uint32_t ramp = r.in->bendRampFrames();
  REQUIRE(ramp > 0);
  // Channel 3's pressure and CC 74 BEFORE its note-on (as MPE controllers send them): the note starts there.
  r.push(msg(0, 0xD2, 64, 0));
  r.push(msg(0, 0xB2, 74, 100));
  r.push(msg(0, 0x91, 69, 100));  // A4 on member channel 2: defaults
  r.push(msg(0, 0x92, 64, 100));  // E4 on member channel 3
  auto ev = r.block(64, {1});
  REQUIRE(ev[1].size() == 4);
  CHECK(ev[1][0].kind == e::NoteEventKind::NoteOn);
  CHECK(ev[1][1].kind == e::NoteEventKind::NoteOn);
  const uint32_t a = ev[1][0].noteId, e4 = ev[1][1].noteId;
  CHECK(ev[1][2].kind == e::NoteEventKind::Pressure);
  CHECK(ev[1][2].noteId == e4);
  CHECK(ev[1][2].gain == doctest::Approx(64.0f / 127.0f));
  CHECK(ev[1][2].rampFrames == 0);  // a start value steps
  CHECK(ev[1][3].kind == e::NoteEventKind::Timbre);
  CHECK(ev[1][3].gain == doctest::Approx(100.0f / 127.0f));
  // Pressure on channel 2 moves A4 only; CC 74 on channel 3 E4 only; both glide like a bend.
  r.push(msg(0, 0xD1, 127, 0));
  r.push(msg(0, 0xB2, 74, 10));
  ev = r.block(64, {1});
  REQUIRE(ev[1].size() == 2);
  CHECK((ev[1][0].kind == e::NoteEventKind::Pressure && ev[1][0].noteId == a && ev[1][0].gain == 1.0f));
  CHECK(ev[1][0].rampFrames == ramp);
  CHECK((ev[1][1].kind == e::NoteEventKind::Timbre && ev[1][1].noteId == e4));
  CHECK(ev[1][1].gain == doctest::Approx(10.0f / 127.0f));
  // The master channel's pressure / CC 74 are not per-note (mappings only): nothing.
  r.push(msg(0, 0xD0, 90, 0));
  r.push(msg(0, 0xB0, 74, 90));
  ev = r.block(64, {1});
  CHECK(ev[1].empty());
  // Poly aftertouch: that key's note only.
  r.push(msg(0, 0xA1, 69, 32));
  r.push(msg(0, 0xA1, 70, 99));  // no such note held on channel 2
  ev = r.block(64, {1});
  REQUIRE(ev[1].size() == 1);
  CHECK((ev[1][0].kind == e::NoteEventKind::Pressure && ev[1][0].noteId == a));
  CHECK(ev[1][0].gain == doctest::Approx(32.0f / 127.0f));
  // E4 released: channel 3 resets, so a new note there starts at the defaults (no expression events).
  r.push(msg(0, 0x82, 64, 0));
  r.push(msg(0, 0x92, 60, 100));
  ev = r.block(64, {1});
  REQUIRE(ev[1].size() == 2);
  CHECK(ev[1][0].kind == e::NoteEventKind::NoteOff);
  CHECK(ev[1][1].kind == e::NoteEventKind::NoteOn);
  CHECK(r.in->stats().expressions == 3);  // the movements (start values are part of their note-on)
  // The record tap: On records with the start values, one Pressure / Timbre record per movement.
  std::vector<e::LiveNoteRecord> recs;
  e::LiveNoteRecord rec;
  while (r.in->popRecord(rec)) recs.push_back(rec);
  REQUIRE(recs.size() == 2 + 2 + 1 + 1 + 1);
  CHECK(recs[1].kind == e::LiveNoteRecord::Kind::On);
  CHECK(recs[1].pressure == doctest::Approx(64.0f / 127.0f));
  CHECK(recs[1].timbre == doctest::Approx(100.0f / 127.0f));
  CHECK(recs[2].kind == e::LiveNoteRecord::Kind::Pressure);
  CHECK(recs[2].raw.d1 == 69);
  CHECK(recs[3].kind == e::LiveNoteRecord::Kind::Timbre);
  CHECK(recs[3].raw.d1 == 64);
  CHECK(recs[3].timbre == doctest::Approx(10.0f / 127.0f));
  // Capture MIDI keeps the start values and every movement as points of their notes.
  std::vector<e::CapturedNote> notes;
  cap->read(0, notes);
  REQUIRE(notes.size() == 3);
  CHECK(notes[1].pressure == doctest::Approx(64.0f / 127.0f));
  CHECK(notes[1].timbre == doctest::Approx(100.0f / 127.0f));
  CHECK(notes[0].timbre == e::kDefaultTimbre);
  std::vector<e::CapturedPoint> pts;
  cap->readPoints(0, pts);
  REQUIRE(pts.size() == 3);
  CHECK((pts[0].note == notes[0].seq && pts[0].kind == e::CaptureMove::Pressure && pts[0].value == 1.0f));
  CHECK((pts[1].note == notes[1].seq && pts[1].kind == e::CaptureMove::Timbre));
  CHECK((pts[2].note == notes[0].seq && pts[2].value == doctest::Approx(32.0f / 127.0f)));
  pts.clear();
  cap->readPoints(notes[1].seq, pts);  // from a later note on
  CHECK(pts.size() == 1);
}

TEST_CASE("live input (VP.10b): without MPE channel pressure / CC 74 are not per-note; poly aftertouch still is") {
  Rig r;
  r.in->publish(mpeImage({track(1, 1u)}, e::LiveMpe::Off));
  r.push(msg(0, 0x91, 69, 100));
  r.push(msg(0, 0x91, 72, 100));
  auto ev = r.block(64, {1});
  REQUIRE(ev[1].size() == 2);
  const uint32_t c5 = ev[1][1].noteId;
  r.push(msg(0, 0xD1, 100, 0));
  r.push(msg(0, 0xB1, 74, 100));
  ev = r.block(64, {1});
  CHECK(ev[1].empty());
  r.push(msg(0, 0xA1, 72, 50));
  ev = r.block(64, {1});
  REQUIRE(ev[1].size() == 1);
  CHECK((ev[1][0].kind == e::NoteEventKind::Pressure && ev[1][0].noteId == c5));
}

// ---- VP.13b: MPE rates (VP review M10 / M11 / L17) ------------------------------------------------------------------

TEST_CASE("live input (VP.13b): MPE movements coalesce per note and kind — one Pressure / Timbre per block, a bend per "
          "glide; the newest value wins, from the first one's time (RtScope)") {
  Rig r;
  r.in->publish(mpeImage({track(1, 1u)}, e::LiveMpe::On));
  for (uint8_t ch = 1; ch <= 10; ++ch) r.push(msg(0, static_cast<uint8_t>(0x90 | ch), static_cast<uint8_t>(50 + ch), 100));
  auto ev = r.block(512, {1});
  REQUIRE(ev[1].size() == 10);
  // Ten fingers, three dimensions, 30 messages each in one block (~1 / ms at 512 frames): 900 movements.
  for (int i = 0; i < 30; ++i)
    for (uint8_t ch = 1; ch <= 10; ++ch) {
      const uint8_t v = static_cast<uint8_t>(i == 29 ? 0 : 20 + i * 3);  // the last: a release to 0
      r.push(msg(0, static_cast<uint8_t>(0xD0 | ch), v, 0));
      r.push(msg(0, static_cast<uint8_t>(0xB0 | ch), 74, static_cast<uint8_t>(v + 1)));
      r.push(wheel(0, ch, (i + 1) / 64.0));
    }
  ev = r.block(512, {1});
  std::map<std::pair<uint32_t, int>, std::vector<e::NoteEvent>> by;
  for (const e::NoteEvent& x : ev[1]) by[{x.noteId, int(x.kind)}].push_back(x);
  CHECK(ev[1].size() == 30);  // (stamp 0: every message at the block start, inside one glide)
  for (const auto& [k, v] : by) {
    REQUIRE(v.size() == 1);
    if (k.second == int(e::NoteEventKind::Pressure)) CHECK(v[0].gain == 0.0f);  // the release is not lost
    if (k.second == int(e::NoteEventKind::Timbre)) CHECK(v[0].gain == doctest::Approx(1.0f / 127.0f));
  }
  CHECK(r.in->stats().coalesced == 900 - 30);
  // A later block queues afresh.
  r.push(msg(0, 0xD1, 90, 0));
  ev = r.block(512, {1});
  REQUIRE(ev[1].size() == 1);
  CHECK(ev[1][0].gain == doctest::Approx(90.0f / 127.0f));
}

TEST_CASE("live input (VP.13b): expression records stop at 3/4 of the record ring; a note-off always fits") {
  Rig r;
  r.in->publish(mpeImage({track(1, 1u)}, e::LiveMpe::On));
  r.in->setRecording(true);
  r.push(msg(0, 0x91, 60, 100));
  r.block(64, {1});
  // A stalled UI (nothing popped) and 6000 pressure movements.
  for (int b = 0; b < 2; ++b) {
    for (int i = 0; i < 3000; ++i) r.push(msg(0, 0xD1, static_cast<uint8_t>(i & 1 ? 30 : 31), 0));
    r.block(64, {1});
  }
  r.push(msg(0, 0x81, 60, 0));
  r.block(64, {1});
  CHECK(r.in->stats().recordDrops > 0);
  std::vector<e::LiveNoteRecord> recs;
  e::LiveNoteRecord rec;
  while (r.in->popRecord(rec)) recs.push_back(rec);
  REQUIRE(recs.size() >= 2);
  CHECK(recs.size() <= 4096 * 3 / 4 + 2);
  CHECK(recs.front().kind == e::LiveNoteRecord::Kind::On);
  CHECK(recs.back().kind == e::LiveNoteRecord::Kind::Off);
}

TEST_CASE("live input (VP.13b): capture points thinned to one per note and kind per ms (the newest kept); a full ring "
          "says which notes lost movements") {
  Rig r;
  auto cap = std::make_shared<e::CaptureRing>(64);
  e::LiveTrackDesc t = track(1, 1u);
  t.capture = cap;
  r.in->publish(mpeImage({t}, e::LiveMpe::On));
  r.block(256, {1});  // (past the first ms)
  r.push(msg(0, 0x91, 60, 100));
  r.block(64, {1});
  for (int i = 0; i < 50; ++i) r.push(msg(0, 0xD1, static_cast<uint8_t>(10 + i), 0));
  r.block(64, {1});
  std::vector<e::CapturedPoint> pts;
  cap->readPoints(0, pts);
  REQUIRE(pts.size() == 2);  // the first, and the newest held back to the block's end
  CHECK(pts[0].value == doctest::Approx(10.0f / 127.0f));
  CHECK(pts[1].value == doctest::Approx(59.0f / 127.0f));
  CHECK(cap->pointsLostBefore() == 0);
  // A held-back movement is written before its note ends.
  r.push(msg(0, 0xD1, 100, 0));
  r.push(msg(0, 0xD1, 101, 0));
  r.push(msg(0, 0x81, 60, 0));
  r.block(64, {1});
  pts.clear();
  cap->readPoints(0, pts);
  REQUIRE(pts.size() == 4);
  CHECK(pts[3].value == doctest::Approx(101.0f / 127.0f));
  // 15 notes moving every block until the points wrap: the first notes are reported.
  for (uint8_t ch = 1; ch <= 15; ++ch) r.push(msg(0, static_cast<uint8_t>(0x90 | ch), static_cast<uint8_t>(40 + ch), 100));
  r.block(64, {1});
  for (uint32_t b = 0; b < e::kCapturePoints / 15 + 2; ++b) {
    for (uint8_t ch = 1; ch <= 15; ++ch) r.push(msg(0, static_cast<uint8_t>(0xD0 | ch), static_cast<uint8_t>(b & 1 ? 20 : 21), 0));
    r.block(64, {});
  }
  CHECK(cap->pointsLostBefore() >= 1);  // the first note's points were overwritten
}

TEST_CASE("live input (VP.13b): control feedback — the newest position per mapping always arrives, a full ring defers it; "
          "writes deduplicated by stamp (RtScope)") {
  auto ports = std::make_shared<e::LivePorts>(4096);
  e::LiveInputConfig cfg;
  cfg.sampleRate = kSr;
  cfg.clockHz = kSr;
  cfg.controlRing = 2;  // a UI that does not keep up
  LiveInput in(cfg, ports);
  std::vector<e::LiveControlDesc> cs;
  for (uint8_t i = 0; i < 4; ++i)
    cs.push_back(controlDesc(1u, 0, e::ControlSource::Cc, static_cast<uint8_t>(20 + i), 100u + i, e::ControlTakeover::None,
                             0.0f, 1u + i));
  // A second mapping on param 100 (another CC): one write per param per block.
  cs.push_back(controlDesc(1u, 0, e::ControlSource::Cc, 30, 100u, e::ControlTakeover::None, 0.0f, 9));
  in.publish(controlImage(cs));
  int64_t now = 0;
  auto block = [&] {
    LiveInput::Block b;
    b.start = now;
    b.frames = 64;
    pq::RtScope rt;
    in.process(b);
    now += 64;
  };
  for (uint8_t v = 1; v <= 40; ++v)
    for (uint8_t i = 0; i < 4; ++i) REQUIRE(ports->push(0, msg(0, 0xB0, static_cast<uint8_t>(20 + i), v)));
  REQUIRE(ports->push(0, msg(0, 0xB0, 30, 5)));
  block();
  CHECK(in.controlWrites().size() == 4);  // params 100 … 103, 100 once (its last value: CC 30's)
  for (const LiveInput::ParamWrite& w : in.controlWrites())
    if (w.index == 100u) CHECK(w.value == doctest::Approx(5.0f / 127.0f));
  // The UI pops between blocks; every mapping's newest position arrives (two per block fit the ring).
  std::map<uint32_t, float> got;
  e::ControlFeedback fb;
  for (int k = 0; k < 4; ++k) {
    while (in.popControl(fb)) got[fb.tag] = fb.position;
    block();
  }
  while (in.popControl(fb)) got[fb.tag] = fb.position;
  REQUIRE(got.size() == 5);
  for (uint32_t t = 1; t <= 4; ++t) CHECK(got[t] == doctest::Approx(40.0f / 127.0f));
  CHECK(got[9] == doctest::Approx(5.0f / 127.0f));
  CHECK(in.stats().controlDrops == 0);
  // A newer value replaces one still waiting: the UI sees the newest.
  REQUIRE(ports->push(0, msg(0, 0xB0, 20, 90)));
  REQUIRE(ports->push(0, msg(0, 0xB0, 21, 91)));
  REQUIRE(ports->push(0, msg(0, 0xB0, 22, 92)));
  block();  // 2 pushed, CC 22 waits
  REQUIRE(ports->push(0, msg(0, 0xB0, 22, 99)));
  block();
  got.clear();
  for (int k = 0; k < 4; ++k) {
    while (in.popControl(fb)) got[fb.tag] = fb.position;
    block();
  }
  CHECK(got[3] == doctest::Approx(99.0f / 127.0f));
  CHECK(got[1] == doctest::Approx(90.0f / 127.0f));
}
