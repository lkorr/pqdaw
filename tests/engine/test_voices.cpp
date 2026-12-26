// T1.8: voices — the event list, allocation and stealing, sample-accurate voice.* signals, lane state reset,
// voice end, the steal fade, 64 voices under heavy note traffic without allocation; AP.3 glide shapes (also an arp's).
#include <doctest/doctest.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include "interp_harness.h"
#include "pq/core/alloc_trap.h"
#include "pq/core/denormal_guard.h"
#include "pq/engine/arp.h"
#include "pq/engine/interpreter.h"
#include "pq/engine/note_events.h"
#include "pq/engine/voices.h"

using namespace interp_test;
using eng::NoteEvent;
using eng::VoiceConfig;

namespace {

constexpr double kSr = 48000.0;

// Probes every audio-rate voice.* signal through voice outs (the engine mixes them with the lane gain).
const char* kProbe = R"(
patch Probe {
  out y : audio voice
  out f : audio voice
  out trig : audio voice
  out c : audio voice
  y = gate_to_real(voice.gate) * voice.velocity
  f = voice.hz
  trig = gate_to_real(voice.trigger)
  c = voice.cents
}
)";

// A held sine: never silent while sounding (steal / fade tests).
const char* kSine = R"(
patch Sine {
  out y : audio voice
  y = sine(phasor(voice.hz)) * 0.3
}
)";

// The phase of a per-voice phasor; ends itself one block after note-off through `done`.
const char* kPhase = R"(
patch Phase {
  out ph : audio voice
  out done : bool voice
  ph = phasor(voice.hz)
  done = not(voice.gate)
}
)";

// No voice out at all: the voices are reduced inside the patch (voice end falls back to the release timeout).
const char* kInternal = R"(
patch Internal {
  out g : audio global
  g = voice_sum(gate_to_real(voice.gate) * voice.velocity)
}
)";

// A per-voice feedback echo through a delay line (moving a voice must re-align its ring).
const char* kEcho = R"(
patch Echo {
  out y : audio voice
  x = sine(phasor(voice.hz)) * gate_to_real(voice.gate) * 0.2
  e = delay(x + e * 0.6, 3ms, 10ms)
  y = x + e
}
)";

struct Ev {
  int64_t t;
  NoteEvent e;
};

const Patch& schedPatch(const Compiled& c) { return c.sched.rewritten ? c.sched.rewritten->patch : c.typed.patch; }

struct Rig {
  Compiled c;
  std::unique_ptr<eng::ProgramImage> img;
  eng::VoiceEngine ve;
  eng::EventBuffer buf{4096};
  std::vector<std::vector<float>> globalOut;
  std::vector<float*> globalPtr;
  int64_t time = 0;
  uint64_t rtViolations = 0;
  std::vector<float> params;  // TMM.13-fix1 L5: the param block (empty: the defaults)

  Rig(Compiled compiled, VoiceConfig cfg, uint32_t groups, uint32_t maxBlock = 128, bool useDone = true)
      : c(std::move(compiled)) {
    eng::InterpretOptions io;
    io.maxBlockFrames = maxBlock;
    io.maxVoiceGroups = groups;
    auto built = buildRigImage(c.sched, io);
    REQUIRE_MESSAGE(built.ok(), (built.ok() ? "" : built.error().message));
    img = std::move(built.value());
    if (useDone) cfg.doneSlot = eng::findVoiceSlot(img->io(), schedPatch(c), "done");
    cfg.maxVoices = std::min(cfg.maxVoices, groups * 8);
    // The Probe's pitch outputs are not audio: only `y` decides silence and level.
    if (const uint32_t y = eng::findVoiceSlot(img->io(), schedPatch(c), "y"); y != eng::kNoSlot && cfg.monitorMask == 0)
      cfg.monitorMask = 1u << y;
    const auto st = ve.prepare(img.get(), cfg);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? "" : st.error().message));
    globalOut.assign(img->io().globalOut.size(), std::vector<float>(maxBlock));
    for (auto& g : globalOut) globalPtr.push_back(g.data());
  }
  Rig(const char* text, VoiceConfig cfg, uint32_t groups, uint32_t maxBlock = 128, bool useDone = true)
      : Rig(compileText(text, kSr), cfg, groups, maxBlock, useDone) {}

  uint32_t mixIndex(std::string_view name) const {
    for (uint32_t i = 0; i < ve.numMixes(); ++i)
      if (schedPatch(c).nodeName(img->io().voiceOut[ve.mixSlot(i)].node) == name) return i;
    FAIL("no mix named " << name);
    return 0;
  }

  // Renders `frames` frames in blocks of `block`; events at absolute times (≥ time). Returns every mix (and, last,
  // global out 0 if any) per sample. `perBlock` is called after each block with its start time and length.
  template <class F>
  std::vector<std::vector<float>> run(uint32_t frames, uint32_t block, const std::vector<Ev>& evs, F&& perBlock) {
    const uint32_t nm = ve.numMixes() + (globalOut.empty() ? 0u : 1u);
    std::vector<std::vector<float>> out(nm);
    size_t next = 0;
    while (next < evs.size() && evs[next].t < time) ++next;
    pq::DenormalGuard dg;
    for (uint32_t done = 0; done < frames;) {
      const uint32_t n = std::min(block, frames - done);
      buf.clear();
      while (next < evs.size() && evs[next].t < time + n) {
        NoteEvent e = evs[next].e;
        e.frame = static_cast<uint32_t>(evs[next].t - time);
        buf.push(e);
        ++next;
      }
      eng::ProcessContext ctx;
      ctx.frames = n;
      ctx.sampleRate = kSr;
      ctx.sampleTime = time;
      ctx.out = globalPtr.data();
      ctx.numOut = static_cast<uint32_t>(globalPtr.size());
      ctx.events = &buf.list();
      if (!params.empty()) {
        ctx.params = params.data();
        ctx.numParams = static_cast<uint32_t>(params.size());
      }
      rtViolations += pq::alloc_trap::countRtViolations([&] { ve.process(ctx); });
      for (uint32_t i = 0; i < ve.numMixes(); ++i) out[i].insert(out[i].end(), ve.mix(i), ve.mix(i) + n);
      if (!globalOut.empty()) out.back().insert(out.back().end(), globalOut[0].begin(), globalOut[0].begin() + n);
      perBlock(time, n);
      time += n;
      done += n;
    }
    return out;
  }
  std::vector<std::vector<float>> run(uint32_t frames, uint32_t block, const std::vector<Ev>& evs = {}) {
    return run(frames, block, evs, [](int64_t, uint32_t) {});
  }
};

Ev on(int64_t t, uint32_t id, float hz, float vel = 0.8f) { return {t, eng::noteOn(0, id, hz, vel)}; }
Ev off(int64_t t, uint32_t id, float rel = 0.5f) { return {t, eng::noteOff(0, id, rel)}; }
Ev pitch(int64_t t, uint32_t id, float hz, uint32_t ramp = 0) { return {t, eng::notePitch(0, id, hz, ramp)}; }

}  // namespace

// T1.8-fix1 (M7): this test used to require that a full buffer drop an incoming NoteOff, i.e. it pinned the
// stuck-note bug. A full buffer now drops the newest NoteOn (then Pitch) instead, and merges offs as a last resort.
TEST_CASE("voices: EventBuffer keeps frame order (stable); overflow drops note-ons, never note-offs") {
  eng::EventBuffer b(4);
  CHECK(b.push(eng::noteOn(10, 1, 100.0f, 1.0f)));
  CHECK(b.push(eng::noteOn(3, 2, 100.0f, 1.0f)));
  CHECK(b.push(eng::noteOff(10, 3)));
  CHECK(b.push(eng::noteOff(0, 4)));
  {
    const eng::EventList& l = b.list();
    REQUIRE(l.count == 4);
    CHECK(l.events[0].noteId == 4);
    CHECK(l.events[1].noteId == 2);
    CHECK(l.events[2].noteId == 1);  // same frame: push order
    CHECK(l.events[3].noteId == 3);
  }
  CHECK_FALSE(b.push(eng::noteOn(1, 9, 100.0f, 1.0f)));  // full: an incoming note-on is dropped
  CHECK(b.push(eng::noteOff(0, 5)));                     // full: the newest note-on (id 1) makes room
  CHECK(b.dropped() == 2);
  {
    const eng::EventList& l = b.list();
    REQUIRE(l.count == 4);
    CHECK(l.events[0].noteId == 4);
    CHECK(l.events[1].noteId == 5);
    CHECK(l.events[2].noteId == 2);
    CHECK(l.events[3].noteId == 3);
  }
  // T7.16b (M7 review L16): an incoming expression event never displaces a note-on; it is dropped.
  CHECK_FALSE(b.push(eng::notePitch(20, 2, 200.0f)));
  CHECK(b.push(eng::noteOff(30, 6)));  // no expression in the buffer: the last note-on (id 2) makes room for an off
  CHECK(b.dropped() == 4);
  CHECK(b.list().events[3].noteId == 6);
  CHECK(b.list().events[3].kind == eng::NoteEventKind::NoteOff);
  // Only offs left: a further off merges with the newest one into an AllNotesOff at the earlier frame.
  CHECK_FALSE(b.push(eng::noteOff(25, 7)));
  CHECK(b.mergedOffs() == 1);
  REQUIRE(b.size() == 4);
  CHECK(b.list().events[3].kind == eng::NoteEventKind::AllNotesOff);
  CHECK(b.list().events[3].frame == 25);
  CHECK_FALSE(b.push(eng::noteOff(40, 8)));  // covered by that AllNotesOff (no note starts in this block)
  CHECK(b.size() == 4);
  CHECK(b.list().events[3].kind == eng::NoteEventKind::AllNotesOff);
  CHECK_FALSE(b.push(NoteEvent{50, eng::NoteEventKind::AllSoundOff}));  // stronger: merged into an AllSoundOff
  CHECK(b.list().events[3].kind == eng::NoteEventKind::AllSoundOff);
  CHECK(b.list().events[3].frame == 25);
  for (uint32_t i = 1; i < b.size(); ++i) CHECK(b.list().events[i - 1].frame <= b.list().events[i].frame);
  CHECK(pq::alloc_trap::countRtViolations([&] {
          b.clear();
          b.push(eng::noteOn(1, 9, 1.0f, 1.0f));
        }) == 0);
}

TEST_CASE("voices (T7.16b, M7 review L16): a full EventBuffer drops expression before notes") {
  eng::EventBuffer b(2);
  CHECK(b.push(eng::notePitch(0, 1, 100.0f)));
  CHECK(b.push(eng::noteGain(1, 1, 0.5f)));
  CHECK(b.push(eng::noteOn(2, 2, 100.0f, 1.0f)));  // the newest expression event (the gain) makes room
  CHECK(b.dropped() == 1);
  REQUIRE(b.size() == 2);
  CHECK(b.list().events[0].kind == eng::NoteEventKind::Pitch);
  CHECK(b.list().events[1].kind == eng::NoteEventKind::NoteOn);
  CHECK_FALSE(b.push(eng::notePitch(3, 2, 200.0f)));  // expression never displaces a note
  CHECK(b.push(eng::noteOff(4, 1)));                  // an off: the remaining pitch event goes first
  REQUIRE(b.size() == 2);
  CHECK(b.list().events[0].kind == eng::NoteEventKind::NoteOn);
  CHECK(b.list().events[1].kind == eng::NoteEventKind::NoteOff);
  CHECK(b.dropped() == 3);
}

TEST_CASE("voices: an event at frame k takes effect at sample k, for every block size") {
  // Note-on / note-off / pitch steps placed on and around block boundaries.
  const std::vector<Ev> evs = {on(0, 1, 110.0f, 0.5f),  on(31, 2, 220.0f, 0.25f), on(32, 3, 330.0f, 0.125f),
                               on(33, 4, 440.0f, 1.0f), off(64, 1),              off(97, 2),
                               pitch(100, 3, 660.0f),   off(127, 4),             off(200, 3)};
  std::vector<float> refY;
  for (uint32_t block : {1u, 7u, 31u, 32u, 37u, 64u, 128u}) {
    INFO("block " << block);
    VoiceConfig cfg;
    Rig r(kProbe, cfg, 2);
    const auto out = r.run(300, block, evs);
    const auto& y = out[r.mixIndex("y")];
    const auto& f = out[r.mixIndex("f")];
    const auto& tr = out[r.mixIndex("trig")];
    for (uint32_t t = 0; t < 300; ++t) {
      INFO("t " << t);
      // y = Σ gate · velocity: exact steps at the event samples.
      const float e1 = t < 64 ? 0.5f : 0.0f;
      const float e2 = t >= 31 && t < 97 ? 0.25f : 0.0f;
      const float e3 = t >= 32 && t < 200 ? 0.125f : 0.0f;
      const float e4 = t >= 33 && t < 127 ? 1.0f : 0.0f;
      CHECK(y[t] == doctest::Approx(e1 + e2 + e3 + e4).epsilon(1e-6));
      // trigger: one sample at each onset.
      const float trig = (t == 0 || t == 31 || t == 32 || t == 33) ? 1.0f : 0.0f;
      CHECK(tr[t] == trig);
      // voice.hz (gain-weighted sum over voices: every started voice still has gain 1 until it ends).
      float hz = 110.0f;
      if (t >= 31) hz += 220.0f;
      if (t >= 32) hz += t >= 100 ? 660.0f : 330.0f;
      if (t >= 33) hz += 440.0f;
      CHECK(f[t] == doctest::Approx(hz).epsilon(1e-6));
    }
    CHECK(r.rtViolations == 0);
    CHECK(r.ve.stats().noteOns == 4);
    CHECK(r.ve.stats().noteOffs == 4);
    if (refY.empty()) refY = y;
    CHECK(y == refY);
  }
}

TEST_CASE("voices: voice.cents follows voice.hz; pitch steps and glides (linear in cents)") {
  VoiceConfig cfg;
  Rig r(kProbe, cfg, 1);
  const auto out = r.run(400, 64, {on(10, 1, 200.0f), pitch(50, 1, 400.0f, 100), pitch(300, 1, 300.0f)});
  const auto& f = out[r.mixIndex("f")];
  const auto& c = out[r.mixIndex("c")];
  CHECK(f[9] == 0.0f);
  CHECK(f[10] == 200.0f);
  CHECK(f[50] == 200.0f);
  CHECK(f[100] == doctest::Approx(200.0 * std::sqrt(2.0)).epsilon(1e-5));
  CHECK(f[150] == 400.0f);  // reaches the target exactly
  CHECK(f[299] == 400.0f);
  CHECK(f[300] == 300.0f);
  for (uint32_t t = 51; t <= 150; ++t) CHECK(f[t] > f[t - 1]);
  const double ref = cfg.referenceHz;
  CHECK(c[10] == doctest::Approx(1200.0 * std::log2(200.0 / ref)).epsilon(1e-5));
  CHECK(c[100] == doctest::Approx(1200.0 * std::log2(200.0 * std::sqrt(2.0) / ref)).epsilon(1e-5));
  CHECK(c[150] == doctest::Approx(1200.0 * std::log2(400.0 / ref)).epsilon(1e-6));
  for (uint32_t t = 52; t < 150; ++t)  // linear in cents: constant step
    CHECK((c[t] - c[t - 1]) == doctest::Approx(c[51] - c[50]).epsilon(1e-3));
  CHECK(r.ve.stats().pitchEvents == 2);
}

// T1.8-fix1 (H1): free lanes used to read hz 0, which turns 1 / voice.hz into inf (and 0 · inf = NaN in the mix);
// they now read referenceHz (cents 0). Pre-onset frames keep hz 0 (block-boundary independence) and gain 0.
TEST_CASE("voices: free lanes read referenceHz, pre-onset frames hz 0, gate false; param-rate signals are patterns") {
  VoiceConfig cfg;
  Rig r(kProbe, cfg, 2);
  NoteEvent e = eng::noteOn(0, 7, 330.0f, 0.6f);
  e.ratio = 1.5f;
  e.harmonic = 3.0f;
  e.unisonCount = 2;
  e.unisonIndex = 1;
  r.run(64, 64, {on(0, 1, 110.0f), {20, e}});
  REQUIRE(r.ve.laneStatus(1) == eng::LaneStatus::Held);
  const float* hz = r.ve.signal(0, eng::VoiceSignal::Hz);
  const float* gate = r.ve.signal(0, eng::VoiceSignal::Gate);
  for (uint32_t t = 0; t < 64; ++t) {
    CHECK(hz[t * 8 + 0] == 110.0f);
    CHECK(hz[t * 8 + 1] == (t < 20 ? 0.0f : 330.0f));
    CHECK(std::bit_cast<uint32_t>(gate[t * 8 + 1]) == (t < 20 ? 0u : 0xFFFFFFFFu));
    CHECK(hz[t * 8 + 2] == static_cast<float>(cfg.referenceHz));  // free lane
    CHECK(r.ve.signal(0, eng::VoiceSignal::Cents)[t * 8 + 2] == 0.0f);
    if (t < 20) CHECK(r.ve.signal(0, eng::VoiceSignal::Cents)[t * 8 + 1] == eng::kIdleCents);
    CHECK(r.ve.gain(0)[t * 8 + 1] == (t < 20 ? 0.0f : 1.0f));
  }
  CHECK(r.ve.signal(0, eng::VoiceSignal::Velocity)[1] == 0.6f);
  CHECK(r.ve.signal(0, eng::VoiceSignal::Ratio)[1] == 1.5f);
  CHECK(r.ve.signal(0, eng::VoiceSignal::Harmonic)[1] == 3.0f);
  CHECK(r.ve.signal(0, eng::VoiceSignal::UnisonCount)[1] == 2.0f);
  CHECK(r.ve.signal(0, eng::VoiceSignal::Index)[1] == 1.0f);
  CHECK(r.ve.signal(0, eng::VoiceSignal::Ratio)[0] == 1.0f);
  r.run(64, 64, {off(70, 1, 0.3f)});
  CHECK(r.ve.signal(0, eng::VoiceSignal::Release)[0] == 0.3f);
  // Steady blocks re-use the buffers (nothing re-rendered) and stay correct.
  const auto out = r.run(256, 64);
  CHECK(out[r.mixIndex("f")][255] == 440.0f);  // the released 110 Hz voice still sounds (y = 0 for < 20 ms)
}

TEST_CASE("voices: allocation packs voices into the fullest occupied group; voices end on silence") {
  VoiceConfig cfg;
  cfg.silenceMs = 5.0f;  // 240 frames
  Rig r(kProbe, cfg, eng::voiceGroupsFor(64), 64);
  std::vector<Ev> evs;
  for (uint32_t i = 0; i < 20; ++i) evs.push_back(on(i, 100 + i, 100.0f + 10.0f * static_cast<float>(i)));
  r.run(64, 64, evs);
  for (uint32_t i = 0; i < 20; ++i) CHECK(r.ve.laneOf(100 + i) == i);
  CHECK(r.ve.liveVoices() == 20);
  CHECK(r.ve.activeGroups() == 3);
  CHECK(r.ve.groupsRunLastBlock() == 3);
  // Release the voices in lanes 2 and 3 (group 0): y drops to 0, so they end after silenceMs.
  r.run(64, 64, {off(70, 102), off(70, 103)});
  CHECK(r.ve.laneStatus(2) == eng::LaneStatus::Released);
  CHECK(r.ve.liveVoices() == 20);
  r.run(64 * 3, 64);
  CHECK(r.ve.laneStatus(2) == eng::LaneStatus::Released);  // 186 silent frames < 240
  r.run(64, 64);
  CHECK(r.ve.laneStatus(2) == eng::LaneStatus::Free);
  CHECK(r.ve.laneStatus(3) == eng::LaneStatus::Free);
  CHECK(r.ve.liveVoices() == 18);
  CHECK(r.ve.stats().voicesEnded == 2);
  // Group 0 holds 6, group 2 holds 4: the new note goes to group 0 (lane 2), not to an empty or emptier group.
  r.run(64, 64, {on(r.time + 5, 500, 900.0f)});
  CHECK(r.ve.laneOf(500) == 2);
  CHECK(r.ve.activeGroups() == 3);
  // All notes off: everything ends and the voice stages stop running.
  r.run(64, 64, {{r.time, NoteEvent{0, eng::NoteEventKind::AllNotesOff}}});
  r.run(64 * 6, 64);
  CHECK(r.ve.liveVoices() == 0);
  CHECK(r.ve.activeGroups() == 0);
  CHECK(r.ve.groupsRunLastBlock() == 0);
  CHECK(r.rtViolations == 0);
}

TEST_CASE("voices: stealing — oldest, released first, quietest, none") {
  SUBCASE("oldest; released voices go first") {
    VoiceConfig cfg;
    cfg.maxVoices = 4;
    Rig r(kProbe, cfg, eng::voiceGroupsFor(4), 64);
    r.run(64, 64, {on(0, 1, 100.0f), on(1, 2, 200.0f), on(2, 3, 300.0f), on(3, 4, 400.0f)});
    r.run(64, 64, {on(70, 5, 500.0f)});
    CHECK(r.ve.stats().steals == 1);
    CHECK(r.ve.laneStatus(r.ve.laneOf(1)) == eng::LaneStatus::Fading);
    CHECK(r.ve.laneStatus(r.ve.laneOf(5)) == eng::LaneStatus::Held);
    CHECK(r.ve.liveVoices() == 4);
    r.run(256, 64);  // the 3 ms fade (144 frames) ends
    CHECK(r.ve.laneOf(1) == eng::kNoSlot);
    r.run(64, 64, {off(r.time + 1, 3), on(r.time + 2, 6, 600.0f)});
    CHECK(r.ve.laneOf(2) != eng::kNoSlot);  // held 2 is older than released 3, but 3 goes first
    CHECK(r.ve.laneStatus(r.ve.laneOf(3)) == eng::LaneStatus::Fading);
    CHECK(r.ve.stats().steals == 2);
    CHECK(r.ve.stats().deferredStarts == 0);
  }
  SUBCASE("quietest (by the monitored outputs' level)") {
    VoiceConfig cfg;
    cfg.maxVoices = 4;
    cfg.steal = eng::StealPolicy::Quietest;
    Rig r(kProbe, cfg, eng::voiceGroupsFor(4), 64);
    r.run(64, 64, {on(0, 1, 100.0f, 0.9f), on(0, 2, 200.0f, 0.2f), on(0, 3, 300.0f, 0.7f), on(0, 4, 400.0f, 0.5f)});
    r.run(64, 64);
    CHECK(r.ve.laneLevel(r.ve.laneOf(2)) < r.ve.laneLevel(r.ve.laneOf(4)));
    r.run(64, 64, {on(r.time + 3, 5, 500.0f)});
    CHECK(r.ve.laneStatus(r.ve.laneOf(2)) == eng::LaneStatus::Fading);
    CHECK(r.ve.laneStatus(r.ve.laneOf(1)) == eng::LaneStatus::Held);
  }
  SUBCASE("none: notes beyond maxVoices are dropped") {
    VoiceConfig cfg;
    cfg.maxVoices = 2;
    cfg.steal = eng::StealPolicy::None;
    Rig r(kProbe, cfg, 1, 64);
    r.run(64, 64, {on(0, 1, 100.0f), on(1, 2, 200.0f), on(2, 3, 300.0f)});
    CHECK(r.ve.laneOf(3) == eng::kNoSlot);
    CHECK(r.ve.stats().droppedNotes == 1);
    CHECK(r.ve.liveVoices() == 2);
  }
}

TEST_CASE("voices: quietest stealing skips voices still in their attack (M1 review L9)") {
  VoiceConfig cfg;
  cfg.maxVoices = 4;
  cfg.steal = eng::StealPolicy::Quietest;  // quietestMinAgeMs 20 ms = 960 frames
  Rig r(kProbe, cfg, eng::voiceGroupsFor(4), 64);
  r.run(64, 64, {on(0, 1, 100.0f, 0.9f), on(0, 2, 200.0f, 0.5f), on(0, 3, 300.0f, 0.7f)});
  r.run(1024, 64);                                // voices 1-3 are > 20 ms old
  r.run(64, 64, {on(r.time, 4, 400.0f, 0.1f)});  // young and (in its block peak) the quietest
  CHECK(r.ve.laneLevel(r.ve.laneOf(4)) < r.ve.laneLevel(r.ve.laneOf(2)));
  r.run(64, 64, {on(r.time + 3, 5, 500.0f)});
  CHECK(r.ve.stats().steals == 1);
  CHECK(r.ve.laneStatus(r.ve.laneOf(2)) == eng::LaneStatus::Fading);  // the quietest mature voice
  CHECK(r.ve.laneStatus(r.ve.laneOf(4)) == eng::LaneStatus::Held);
}

TEST_CASE("voices: NaN and out-of-range velocities reach the patch clamped to [0, 1] (M1 review L9)") {
  VoiceConfig cfg;
  Rig r(kProbe, cfg, 2, 64);
  const float nan = std::numeric_limits<float>::quiet_NaN();
  const auto a = r.run(64, 64, {on(0, 1, 100.0f, nan)});
  const auto b = r.run(64, 64, {off(r.time, 1), on(r.time, 2, 200.0f, 3.0f)});
  const auto c = r.run(64, 64, {off(r.time, 2), on(r.time, 3, 300.0f, -1.0f)});
  const auto& ya = a[r.mixIndex("y")];
  const auto& yb = b[r.mixIndex("y")];
  const auto& yc = c[r.mixIndex("y")];
  for (uint32_t t = 0; t < 64; ++t) {
    INFO("t " << t);
    CHECK(ya[t] == 0.0f);  // NaN → 0 (was NaN in every sample)
    CHECK(yb[t] == 1.0f);  // 3 → 1
    CHECK(yc[t] == 0.0f);  // −1 → 0
  }
}

TEST_CASE("voices: without a free lane the new note waits for the victim's fade (deferred start)") {
  VoiceConfig cfg;
  cfg.maxVoices = 8;  // = lanes: no headroom
  Rig r(kProbe, cfg, 1, 64);
  std::vector<Ev> evs;
  for (uint32_t i = 0; i < 8; ++i) evs.push_back(on(i, i + 1, 100.0f * static_cast<float>(i + 1)));
  r.run(64, 64, evs);
  r.run(64, 64, {on(64 + 10, 9, 950.0f)});  // steals note 1 (lane 0), fade ends at 74 + 144 = 218
  CHECK(r.ve.stats().steals == 1);
  CHECK(r.ve.stats().deferredStarts == 1);
  CHECK(r.ve.laneStatus(0) == eng::LaneStatus::Fading);
  int64_t startBlock = -1;
  uint32_t trig0 = 0;
  r.run(64 * 4, 64, {}, [&](int64_t t0, uint32_t) {
    if (startBlock < 0 && r.ve.laneNote(0) == 9 && r.ve.laneStatus(0) == eng::LaneStatus::Held) {
      startBlock = t0;
      trig0 = std::bit_cast<uint32_t>(r.ve.signal(0, eng::VoiceSignal::Trigger)[0]);
    }
  });
  CHECK(startBlock == 256);  // first block after the fade ended (block 192..255 contains 218)
  CHECK(trig0 == 0xFFFFFFFFu);  // the trigger at frame 0 of that block
}

// DR.1 (VoiceConfig::choke): choke groups by key. A note-on whose key is in group g fades every sounding voice of
// group g — held or released, its own key's too — from its frame over stealFadeMs, and starts in a fresh lane; voices
// of other groups and of no group ring on; a key outside 0 … 127 (−1: unknown) chokes nothing.
TEST_CASE("voices (DR.1): choke groups — a note-on fades its key's group at its frame; others ring; no allocation") {
  auto onKey = [](int64_t t, uint32_t id, float hz, int16_t key, float vel = 0.8f) {
    Ev e = on(t, id, hz, vel);
    e.e.key = key;
    return e;
  };
  VoiceConfig cfg;
  cfg.maxVoices = 16;
  cfg.choke[38] = 1;  // closed hat
  cfg.choke[39] = 1;  // open hat
  cfg.choke[45] = 2;
  Rig r(kProbe, cfg, eng::voiceGroupsFor(16), 64);
  const uint32_t y = r.mixIndex("y");
  // The open hat (39), a kick (36: no group), a pad of group 2 (45), an unknown key.
  r.run(64, 64, {onKey(0, 1, 100.0f, 39), onKey(0, 2, 200.0f, 36, 0.25f), onKey(0, 3, 300.0f, 45, 0.25f), onKey(0, 4, 400.0f, -1, 0.25f)});
  CHECK(r.ve.stats().chokes == 0);
  // The closed hat at frame 10 of the next block: the open hat fades from that frame; nothing else does.
  const auto o = r.run(64 * 4, 64, {onKey(64 + 10, 5, 500.0f, 38, 0.5f)});
  CHECK(r.ve.stats().chokes == 1);
  CHECK(r.ve.stats().steals == 0);
  CHECK(r.ve.laneOf(1) == eng::kNoSlot);  // faded out and freed (144 frames)
  for (const uint32_t id : {2u, 3u, 4u, 5u}) {
    CAPTURE(id);
    REQUIRE(r.ve.laneOf(id) != eng::kNoSlot);
    CHECK(r.ve.laneStatus(r.ve.laneOf(id)) == eng::LaneStatus::Held);
  }
  CHECK(r.ve.liveVoices() == 4);
  {
    const std::vector<float>& m = o[y];
    const float others = 0.75f;  // the three quiet voices
    CHECK(m[9] == doctest::Approx(0.8f + others));                 // before the note: the open hat at its level
    CHECK(m[10] == doctest::Approx(0.8f + others + 0.5f));         // the note's frame: the fade starts at 1, the new voice on
    for (uint32_t f = 11; f < 10 + 144; ++f) {
      CAPTURE(f);
      CHECK(m[f] <= m[f - 1] + 1e-6f);                             // falling
    }
    CHECK(m[10 + 72] == doctest::Approx(0.4f + others + 0.5f).epsilon(0.02));  // half way: a raised cosine at 1/2
    for (uint32_t f = 10 + 145; f < 64 * 4; ++f) CHECK(m[f] == doctest::Approx(others + 0.5f));  // gone after 3 ms
  }
  // The group chokes itself (the closed hat again), and a released voice too (the open hat after its note-off).
  r.run(64, 64, {onKey(r.time + 1, 6, 500.0f, 38)});
  CHECK(r.ve.stats().chokes == 2);
  CHECK(r.ve.laneStatus(r.ve.laneOf(5)) == eng::LaneStatus::Fading);
  r.run(64 * 4, 64, {off(r.time + 1, 6)});
  REQUIRE(r.ve.laneOf(6) != eng::kNoSlot);
  CHECK(r.ve.laneStatus(r.ve.laneOf(6)) == eng::LaneStatus::Released);
  r.run(64, 64, {onKey(r.time + 5, 7, 100.0f, 39)});
  CHECK(r.ve.stats().chokes == 3);
  CHECK(r.ve.laneStatus(r.ve.laneOf(6)) == eng::LaneStatus::Fading);
  // Group 2 is its own: its note chokes voice 3 and not the hats; an unknown key chokes nothing.
  r.run(64, 64, {onKey(r.time + 2, 8, 310.0f, 45), onKey(r.time + 3, 9, 410.0f, -1)});
  CHECK(r.ve.stats().chokes == 4);
  CHECK(r.ve.laneStatus(r.ve.laneOf(3)) == eng::LaneStatus::Fading);
  CHECK(r.ve.laneStatus(r.ve.laneOf(7)) == eng::LaneStatus::Held);
  CHECK(r.ve.laneStatus(r.ve.laneOf(4)) == eng::LaneStatus::Held);
  CHECK(r.ve.laneStatus(r.ve.laneOf(2)) == eng::LaneStatus::Held);
  // A burst of the group in one block: each note cuts the one before it; one survives.
  std::vector<Ev> burst;
  for (uint32_t i = 0; i < 8; ++i) burst.push_back(onKey(r.time + 4 * i, 20 + i, 100.0f + static_cast<float>(i), i % 2 ? 38 : 39));
  r.run(64, 64, burst);
  r.run(64 * 4, 64);
  uint32_t hats = 0;
  for (uint32_t id = 20; id < 28; ++id) hats += r.ve.laneOf(id) != eng::kNoSlot ? 1u : 0u;
  CHECK(hats == 1);
  CHECK(r.ve.laneOf(27) != eng::kNoSlot);
  CHECK(r.ve.stats().droppedNotes == 0);
  CHECK(r.rtViolations == 0);
}

// BR22.E (ticket 2026-12-21_23-24-30): the voice engine retook a released voice of the same pitch with its state.
TEST_CASE("voices: a note at the pitch of a voice that still rings is a voice of its own, bit for bit the note played alone") {
  // Two detuned oscillators per voice: started together they add up at the onset; retaken they were wherever they had
  // drifted to.
  const char* patch = R"(
patch Detuned {
  out y : audio voice
  out ph : audio voice
  y = (sine(phasor(voice.hz)) + sine(phasor(voice.hz * 1.01))) * gate_to_real(voice.gate) * 0.25
  ph = phasor(voice.hz * 1.01)
}
)";
  VoiceConfig cfg;
  cfg.silenceMs = 1000.0f;  // the released voice stays (silent here, so that the second note is all that is heard)
  Rig one(patch, cfg, 2, 64, false), many(patch, cfg, 2, 64, false);
  const auto a = one.run(4096, 64, {on(2005, 2, 220.0f, 0.4f)});
  const auto b = many.run(4096, 64, {on(0, 1, 220.0f), off(1500, 1), on(2005, 2, 220.0f, 0.4f)});
  CHECK(many.ve.laneOf(1) != many.ve.laneOf(2));
  CHECK(many.ve.liveVoices() == 2);
  const size_t y = one.mixIndex("y");
  float peak = 0.0f;
  for (size_t t = 2005; t < a[y].size(); ++t) {
    peak = std::max(peak, std::fabs(a[y][t]));
    REQUIRE(b[y][t] == a[y][t]);
  }
  CHECK(peak > 0.1f);
}

TEST_CASE("voices: lane state is reset to StateInit at note-on (Q29), unless disabled") {
  for (bool reset : {true, false}) {
    INFO("reset " << reset);
    VoiceConfig cfg;
    cfg.resetOnNoteOn = reset;
    Rig r(kPhase, cfg, 1, 64);
    REQUIRE(r.ve.config().doneSlot != eng::kNoSlot);
    // Note 1 plays 300 frames in lane 0, ends through `done` the block after its note-off; note 2 reuses lane 0.
    const auto a = r.run(1024, 64, {on(5, 1, 123.0f), off(305, 1), on(600, 2, 123.0f)});
    CHECK(r.ve.laneOf(2) == 0);
    CHECK(r.ve.stats().voicesEnded == 1);
    const auto& ph = a[r.mixIndex("ph")];
    int same = 0;
    for (uint32_t k = 0; k < 300; ++k) same += ph[5 + k] == ph[600 + k] ? 1 : 0;
    if (reset) {
      CHECK(same == 300);  // the same phase trajectory from each onset
      CHECK(ph[600] == 0.0f);
    } else {
      CHECK(same < 300);
    }
  }
}

// T1.3-fix1 (Q29 B): a free-running source in a voice patch has one instance per voice; `shared(…)` keeps the old
// single global instance, bit for bit what freeRunningPoly = Global (T1.3) gave.
namespace {
std::string noisePair(const char* source) {
  return std::string("patch NoisePair {\n  out a : audio voice\n  out b : audio voice\n  out done : bool voice\n  n = ") +
         source +
         "\n  a = n * gate_to_real(voice.velocity > 0.5)\n  b = n * gate_to_real(voice.velocity <= 0.5)\n"
         "  done = not(voice.gate)\n}\n";
}
double correlation(const std::vector<float>& x, const std::vector<float>& y) {
  double sx = 0, sy = 0, sxx = 0, syy = 0, sxy = 0;
  const size_t n = std::min(x.size(), y.size());
  for (size_t i = 0; i < n; ++i) {
    sx += x[i];
    sy += y[i];
    sxx += static_cast<double>(x[i]) * x[i];
    syy += static_cast<double>(y[i]) * y[i];
    sxy += static_cast<double>(x[i]) * y[i];
  }
  const double cx = sxx - sx * sx / n, cy = syy - sy * sy / n, cxy = sxy - sx * sy / n;
  return cxy / std::sqrt(cx * cy);
}
}  // namespace

TEST_CASE("voices: two simultaneous voices of noise() are decorrelated; shared(noise()) is the old global noise") {
  const std::vector<Ev> notes = {on(0, 1, 200.0f, 0.9f), on(0, 2, 300.0f, 0.3f)};
  Rig voice(compileText(noisePair("noise()"), kSr), {}, 1, 64);
  const auto v = voice.run(48000, 64, notes);
  const double c = correlation(v[voice.mixIndex("a")], v[voice.mixIndex("b")]);
  MESSAGE("per-voice noise: corr " << c);
  CHECK(std::abs(c) < 0.05);
  CHECK(voice.rtViolations == 0);
  // The opt-in: one instance for both voices, identical to the T1.3 default bit for bit.
  Rig shared(compileText(noisePair("shared(noise())"), kSr), {}, 1, 64);
  Rig old(compileText(noisePair("noise()"), kSr, Poly::Global), {}, 1, 64);
  const auto s = shared.run(48000, 64, notes);
  const auto o = old.run(48000, 64, notes);
  CHECK(correlation(s[shared.mixIndex("a")], s[shared.mixIndex("b")]) > 0.999);
  REQUIRE(s.size() == o.size());
  for (size_t m = 0; m < s.size(); ++m) CHECK(std::memcmp(s[m].data(), o[m].data(), s[m].size() * sizeof(float)) == 0);
}

TEST_CASE("voices: an LFO restarts at each note-on (per voice); shared(…) keeps one free-running LFO") {
  const char* perVoice =
      "patch Lfo {\n  out y : audio voice\n  out done : bool voice\n  y = sine(phasor(3Hz)) * gate_to_real(voice.gate)\n"
      "  done = not(voice.gate)\n}\n";
  const char* sharedLfo =
      "patch Lfo {\n  out y : audio voice\n  out done : bool voice\n  y = shared(sine(phasor(3Hz))) * gate_to_real(voice.gate)\n"
      "  done = not(voice.gate)\n}\n";
  const char* oldLfo = perVoice;  // compiled with freeRunningPoly = Global
  const std::vector<Ev> notes = {on(5, 1, 123.0f), off(305, 1), on(1000, 2, 456.0f), off(1300, 2)};
  for (int variant = 0; variant < 3; ++variant) {
    INFO("variant " << variant);
    Rig r(compileText(variant == 1 ? sharedLfo : variant == 0 ? perVoice : oldLfo, kSr, variant == 2 ? Poly::Global : Poly::Voice),
          {}, 1, 64);
    const auto out = r.run(2048, 64, notes);
    const auto& y = out[r.mixIndex("y")];
    int same = 0;
    for (uint32_t k = 0; k < 300; ++k) same += y[5 + k] == y[1000 + k] ? 1 : 0;
    if (variant == 0) {
      CHECK(same == 300);  // the same LFO trajectory from each onset
      CHECK(y[5] == 0.0f);  // sin(0)
    } else {
      CHECK(same < 300);  // one LFO running since the program started
    }
  }
}

TEST_CASE("voices: voice end — done slot, silence after release, release timeout without outputs") {
  SUBCASE("done") {
    VoiceConfig cfg;
    Rig r(kPhase, cfg, 1, 64);
    r.run(64, 64, {on(0, 1, 100.0f)});
    r.run(64, 64, {off(64 + 63, 1)});  // done is true at the last frame of this block
    CHECK(r.ve.laneStatus(0) == eng::LaneStatus::Free);
  }
  SUBCASE("held voices are not ended by silence") {
    VoiceConfig cfg;
    cfg.silenceMs = 1.0f;
    Rig r(kProbe, cfg, 1, 64);
    r.run(64 * 20, 64, {on(0, 1, 100.0f, 0.0f)});  // velocity 0: y is silent, but the note is held
    CHECK(r.ve.laneStatus(0) == eng::LaneStatus::Held);
  }
  SUBCASE("timeout") {
    VoiceConfig cfg;
    cfg.releaseTimeoutMs = 10.0f;  // 480 frames
    Rig r(kInternal, cfg, 1, 64);
    CHECK(r.ve.numMixes() == 0);
    const auto out = r.run(64 * 4, 64, {on(0, 1, 100.0f, 0.5f), off(100, 1)});
    CHECK(out.back()[50] == 0.5f);  // global out (the patch's own voice_sum)
    CHECK(out.back()[100] == 0.0f);
    r.run(64 * 6, 64);  // released at 100: 476 frames at the block ending 576, free after the one ending 640
    CHECK(r.ve.laneStatus(0) == eng::LaneStatus::Free);
    CHECK(r.ve.groupsRunLastBlock() == 1);  // the block in which it ended still ran
    r.run(64, 64);
    CHECK(r.ve.groupsRunLastBlock() == 0);
  }
}

TEST_CASE("voices: a stolen voice fades out without a discontinuity; a hard cut would click") {
  // Two held sines; a third note steals the oldest. Bound: the largest step two sines can make on their own.
  auto maxStep = [](float fadeMs, double& natural) {
    VoiceConfig cfg;
    cfg.maxVoices = 2;
    cfg.stealFadeMs = fadeMs;
    Rig r(kSine, cfg, eng::voiceGroupsFor(2), 64);
    const auto out = r.run(4800, 64, {on(0, 1, 1000.0f), on(0, 2, 1500.0f), on(1000, 3, 700.0f), on(2017, 4, 900.0f)});
    const auto& y = out[0];
    // At most three voices sound at once (the fading victim, the other held voice, the new one): 1000 + 1500 + 700.
    natural = 0.3 * 2.0 * 3.141592653589793 * (1000.0 + 1500.0 + 700.0) / kSr;
    double m = 0.0;
    for (size_t t = 1; t < y.size(); ++t) m = std::max(m, static_cast<double>(std::fabs(y[t] - y[t - 1])));
    CHECK(r.ve.stats().steals == 2);
    CHECK(r.rtViolations == 0);
    return m;
  };
  double natural = 0.0;
  const double faded = maxStep(3.0f, natural);
  CHECK(faded <= natural + 0.3 / 144.0 + 1e-3);
  const double cut = maxStep(0.001f, natural);  // a 1-frame "fade"
  CHECK(cut > natural + 0.05);
  MESSAGE("max step: fade 3 ms " << faded << ", 1 frame " << cut << ", natural bound " << natural);
}

TEST_CASE("voices: FmVoice output from each onset does not depend on block boundaries") {
  std::vector<std::string> skipped;
  auto files = compileFile(fs::path(PQ_TEST_DATA_DIR) / "graph" / "cases" / "fm_voice.pqp", kSr, skipped);
  REQUIRE(files.size() == 1);
  const std::vector<Ev> evs = {on(3, 1, 220.0f, 0.5f), on(40, 2, 330.0f, 0.7f), on(129, 3, 277.0f), off(700, 1),
                               on(701, 4, 440.0f),      off(1500, 2),            off(1501, 3),       off(2000, 4)};
  std::vector<float> ref;
  for (uint32_t block : {1u, 13u, 64u, 128u}) {
    INFO("block " << block);
    Rig r(files[0], VoiceConfig{}, 2, 128);
    const auto out = r.run(2400, block, evs);
    CHECK(r.rtViolations == 0);
    if (ref.empty()) {
      ref = out[0];
      double e = 0;
      for (float v : ref) e += v * v;
      CHECK(e > 1.0);
      continue;
    }
    double maxDiff = 0;
    for (size_t t = 0; t < ref.size(); ++t) maxDiff = std::max(maxDiff, static_cast<double>(std::fabs(out[0][t] - ref[t])));
    CHECK(maxDiff <= 1e-6);
  }
}

TEST_CASE("voices: the image skips voice groups without voices (their state holds, outputs untouched)") {
  Compiled c = compileText(kPhase, kSr);
  eng::InterpretOptions io;
  io.maxBlockFrames = 16;
  io.maxVoiceGroups = 2;
  auto img = buildRigImage(c.sched, io);
  REQUIRE(img.ok());
  std::vector<float> hz(16 * 8, 1000.0f), outs[2];
  const float* sig[eng::kVoiceSignalCount] = {};
  sig[0] = hz.data();
  eng::VoiceGroupIO g[2];
  float* op[2][2];
  for (int k = 0; k < 2; ++k) {
    outs[k].assign(16 * 8, -7.0f);
    op[k][0] = outs[k].data();
    op[k][1] = nullptr;
    g[k].signals = sig;
    g[k].out = op[k];
    g[k].numOut = 2;
  }
  g[0].laneMask = 0;
  g[1].laneMask = 1;
  eng::VoiceTable vt;
  vt.groups = g;
  vt.numGroups = 2;
  eng::ProcessContext ctx;
  ctx.frames = 16;
  ctx.voices = &vt;
  (*img)->process(ctx);
  CHECK(outs[0][5] == -7.0f);  // group 0 did not run
  CHECK(outs[1][15 * 8] > 0.0f);  // group 1 lane 0 advanced
}

TEST_CASE("voices: 64 voices under heavy note traffic — no allocation, consistent bookkeeping") {
  std::vector<std::string> skipped;
  auto files = compileFile(fs::path(PQ_TEST_DATA_DIR) / "graph" / "cases" / "fm_voice.pqp", kSr, skipped);
  REQUIRE(files.size() == 1);
  VoiceConfig cfg;
  cfg.maxVoices = 64;
  Rig r(files[0], cfg, eng::voiceGroupsFor(64), 64);
  uint32_t rng = 12345;
  auto rnd = [&](uint32_t n) {
    rng = rng * 1664525u + 1013904223u;
    return (rng >> 8) % n;
  };
  std::vector<uint32_t> held;
  uint32_t nextId = 1;
  uint32_t maxLive = 0;
  for (int b = 0; b < 1500; ++b) {
    std::vector<Ev> evs;
    for (int k = 0; k < 12; ++k) {
      const int64_t t = r.time + rnd(64);
      const uint32_t what = rnd(10);
      if (what < 5 || held.empty()) {
        const uint32_t id = nextId++;
        evs.push_back(on(t, id, 55.0f * std::exp2(static_cast<float>(rnd(6000)) / 1200.0f), 0.2f + 0.01f * static_cast<float>(rnd(80))));
        held.push_back(id);
      } else if (what < 9) {
        const uint32_t i = rnd(static_cast<uint32_t>(held.size()));
        evs.push_back(off(t, held[i]));
        held.erase(held.begin() + i);
      } else {
        evs.push_back(pitch(t, held[rnd(static_cast<uint32_t>(held.size()))], 300.0f, rnd(200)));
      }
    }
    if (b % 300 == 299) evs.push_back({r.time + 63, NoteEvent{0, eng::NoteEventKind::AllSoundOff}});
    std::sort(evs.begin(), evs.end(), [](const Ev& x, const Ev& y) { return x.t < y.t; });
    const auto out = r.run(64, 64, evs);
    for (float v : out[0]) REQUIRE(std::isfinite(v));
    maxLive = std::max(maxLive, r.ve.liveVoices());
    uint32_t live = 0;
    for (uint32_t l = 0; l < r.ve.lanes(); ++l)
      live += (r.ve.laneStatus(l) == eng::LaneStatus::Held || r.ve.laneStatus(l) == eng::LaneStatus::Released ? 1u : 0u) +
              (r.ve.hasDeferredNote(l) ? 1u : 0u);
    REQUIRE(live == r.ve.liveVoices());
    REQUIRE(live <= 64);
  }
  CHECK(r.rtViolations == 0);
  CHECK(maxLive == 64);
  const eng::VoiceStats& s = r.ve.stats();
  CHECK(s.steals > 0);
  CHECK(s.voicesEnded > 0);
  CHECK(s.droppedEvents == 0);
  MESSAGE("noteOns " << s.noteOns << " steals " << s.steals << " deferred " << s.deferredStarts << " ended "
                     << s.voicesEnded << " unmatched " << s.unmatchedEvents);
}

// A short linear attack/release envelope over two detuned oscillators (z1 loop, phasors, sines).
const char* kPluck = R"(
patch Pluck {
  out y : audio voice
  rate = voice.gate ? 0.01 : -0.002
  level = z1(clip(level + rate, 0, 1))
  y = (sine(phasor(voice.hz)) + sine(phasor(voice.hz * 1.003))) * level * 0.2
}
)";

// TMM.13-fix1 L5: a gain param read at audio rate (a param ramp per voice group while it moves).
const char* kSwell = R"(
patch Swell {
  param g = 0.5 [0..1]
  out y : audio voice
  rate = voice.gate ? 0.01 : -0.002
  level = z1(clip(level + rate, 0, 1))
  y = sine(phasor(voice.hz)) * level * g * 0.4
}
)";

TEST_CASE("voices: compaction moves voices between groups without changing the sound") {
  // Random traffic: bursts of notes with random lengths, 4 s.
  std::vector<Ev> evs;
  uint32_t rng = 2024, id = 1;
  auto rnd = [&](uint32_t n) {
    rng = rng * 1664525u + 1013904223u;
    return (rng >> 8) % n;
  };
  std::vector<std::pair<int64_t, uint32_t>> offs;
  for (int64_t t = 0; t < 4 * 48000; t += 997 + rnd(3000)) {
    const uint32_t n = 1 + rnd(4);
    for (uint32_t k = 0; k < n; ++k, ++id) {
      evs.push_back(on(t + rnd(64), id, 80.0f * std::exp2(static_cast<float>(rnd(4800)) / 1200.0f), 0.5f));
      offs.push_back({t + 200 + rnd(30000), id});
    }
  }
  for (const auto& o : offs) evs.push_back(off(o.first, o.second));
  std::stable_sort(evs.begin(), evs.end(), [](const Ev& a, const Ev& b) { return a.t < b.t; });
  // TMM.13-fix1 L5: the same traffic while a param read at audio rate moves (Swell's gain, every 50 blocks): each move
  // runs the voice groups' param ramps (TX.smooth), whose side-table state moveLane must carry when compaction moves a
  // voice mid-ramp (the ramps' copy was the one RT path no test moved).
  for (int which = 0; which < 3; ++which) {
    const std::string name = which == 0 ? "Pluck" : which == 1 ? "Echo" : "Swell";
    INFO(name);
    std::vector<float> out[2];
    uint64_t moves[2] = {}, groupsRun[2] = {};
    for (int compact = 0; compact < 2; ++compact) {
      VoiceConfig cfg;
      cfg.compact = compact == 1;
      cfg.silenceMs = 5.0f;
      auto r = std::make_unique<Rig>(which == 0 ? kPluck : which == 1 ? kEcho : kSwell, cfg, eng::voiceGroupsFor(64), 64);
      if (which == 2) {
        REQUIRE(r->img->io().params.size() == 1u);
        CHECK(!r->c.sched.ramps.empty());  // the gain's read is ramped
        r->params.assign(1, 0.5f);
      }
      uint32_t block = 0;
      out[compact] = r->run(4 * 48000 + 24000, 64, evs, [&](int64_t, uint32_t) {
        groupsRun[compact] += r->ve.groupsRunLastBlock();
        if (which == 2 && ++block % 50 == 0) r->params[0] = r->params[0] > 0.6f ? 0.2f + 0.001f * static_cast<float>(block % 97) : 0.9f;
      })[0];
      moves[compact] = r->ve.stats().voiceMoves;
      CHECK(r->rtViolations == 0);
      CHECK(r->ve.stats().steals == 0);
    }
    CHECK(moves[0] == 0);
    CHECK(moves[1] > 20);
    CHECK(groupsRun[1] < groupsRun[0]);
    double maxDiff = 0, energy = 0;
    for (size_t t = 0; t < out[0].size(); ++t) {
      maxDiff = std::max(maxDiff, static_cast<double>(std::fabs(out[0][t] - out[1][t])));
      energy += out[0][t] * out[0][t];
    }
    CHECK(energy > 10.0);
    CHECK(maxDiff <= 1e-5);  // only the summation order of the mix differs
    MESSAGE(name << ": moves " << moves[1] << ", groups run " << groupsRun[0] << " -> "
                                               << groupsRun[1] << ", max diff " << maxDiff);
  }
}

TEST_CASE("voices: prepare rejects bad configurations") {
  Compiled c = compileText(kProbe, kSr);
  eng::InterpretOptions io;
  io.maxBlockFrames = 64;
  io.maxVoiceGroups = 1;
  auto img = buildRigImage(c.sched, io);
  REQUIRE(img.ok());
  eng::VoiceEngine ve;
  VoiceConfig cfg;
  cfg.maxVoices = 9;  // > 8 lanes
  CHECK_FALSE(ve.prepare(img->get(), cfg).ok());
  cfg.maxVoices = 0;
  CHECK_FALSE(ve.prepare(img->get(), cfg).ok());
  cfg.maxVoices = 8;
  CHECK(ve.prepare(img->get(), cfg).ok());
  CHECK_FALSE(ve.prepare(nullptr, cfg).ok());
  Compiled global = compileText("patch G {\n  out y : audio\n  y = 1\n}\n", kSr);
  auto gimg = buildRigImage(global.sched, io);
  REQUIRE(gimg.ok());
  CHECK_FALSE(ve.prepare(gimg->get(), cfg).ok());
}

// ---- T1.8-fix1: the M1 review's voice findings (H1, H4, H5, M6, M7, M8, M9, L2) ----------------------------------

// H1 probes (docs/reviews/M1/probes/idle_lane_nan.pqp, nan_lane.pqp): 1 / voice.hz in free and pre-onset lanes.
const char* kIdleLaneNan = R"(
patch IdleLaneNan {
  out out : audio voice mono
  out = sine(phasor(voice.hz)) * (100 / voice.hz)
}
)";
const char* kNanLane = R"(
patch NanLane {
  out out : audio voice mono
  env = gate_to_real(voice.gate)
  out = sine(phasor(voice.hz)) * env * (100 / voice.hz)
}
)";
const char* kNanSum = R"(
patch NanSum {
  out y : audio
  v = sine(phasor(voice.hz)) * gate_to_real(voice.gate) * (100 / voice.hz)
  y = voice_sum(v) * 0.1 + voice_last(v) * 0.01
}
)";

TEST_CASE("voices: 1 / voice.hz never reaches the mix or the patch's reducers as NaN (H1)") {
  for (const char* text : {kIdleLaneNan, kNanLane, kNanSum}) {
    INFO(text);
    VoiceConfig cfg;
    Rig r(text, cfg, 2, 64);
    // Onsets inside blocks (pre-onset frames), releases.
    const auto out = r.run(4800, 64, {on(5, 1, 220.0f), on(37, 2, 330.0f), on(70, 3, 440.0f), off(2000, 1), off(2100, 2),
                                      off(2200, 3)});
    double energy = 0.0;
    for (const auto& ch : out)
      for (float v : ch) {
        REQUIRE(std::isfinite(v));
        energy += static_cast<double>(v) * v;
      }
    CHECK(energy > 1.0);
    CHECK(r.rtViolations == 0);
  }
  // voice_last(100 / voice.hz) reads its lane only from the onset: 0, not inf, before it.
  VoiceConfig cfg;
  Rig r(R"(
patch LastInv {
  out y : audio
  y = voice_last(100 / voice.hz)
}
)", cfg, 1, 64);
  const auto out = r.run(128, 64, {on(10, 1, 400.0f), on(80, 2, 500.0f)});
  for (uint32_t t = 0; t < 10; ++t) CHECK(out.back()[t] == 0.0f);
  CHECK(out.back()[20] == 0.25f);
  CHECK(out.back()[100] == 0.2f);
}

// rise(voice.gate) counts gate edges.
const char* kEdges = R"(
patch Edges {
  out y : audio voice
  out e : audio voice
  y = sine(phasor(voice.hz)) * gate_to_real(voice.gate) * 0.25
  e = gate_to_real(rise(voice.gate))
}
)";

TEST_CASE("voices: abutting same-pitch notes re-attack: a gate edge at each note-on (H4)") {
  SUBCASE("note-on at the same frame as the note-off: a voice of its own, its edge at that frame") {
    // Off and on at 100, and at 191 = the last frame of a 64-block: the same edges for every block size.
    const std::vector<Ev> evs = {on(0, 1, 220.0f), off(100, 1), on(100, 2, 220.0f), off(191, 2), on(191, 3, 220.0f)};
    std::vector<float> refE, refY;
    for (uint32_t block : {1u, 7u, 64u}) {
      INFO("block " << block);
      VoiceConfig cfg;
      Rig r(kEdges, cfg, 1, 64, false);
      const auto out = r.run(320, block, evs);
      const auto& e = out[r.mixIndex("e")];
      const auto& y = out[r.mixIndex("y")];
      float edges = 0.0f;
      for (float v : e) edges += v;
      CHECK(edges == 3.0f);
      CHECK(e[0] == 1.0f);
      CHECK(e[100] == 1.0f);
      CHECK(e[191] == 1.0f);
      CHECK(r.ve.laneStatus(r.ve.laneOf(3)) == eng::LaneStatus::Held);
      CHECK(r.rtViolations == 0);
      if (refE.empty()) {
        refE = e;
        refY = y;
      }
      CHECK(e == refE);
      CHECK(y == refY);
    }
  }
  SUBCASE("a note-off at the same frame as the note-on: a zero-length note, no stuck gate") {
    VoiceConfig cfg;
    cfg.silenceMs = 1.0f;
    Rig r(kEdges, cfg, 1, 64, false);
    r.run(64, 64, {on(0, 1, 220.0f)});
    r.run(64, 64, {off(127, 1), on(127, 2, 220.0f), off(127, 2)});
    r.run(64 * 4, 64);
    CHECK(r.ve.laneOf(2) == eng::kNoSlot);
    CHECK(r.ve.liveVoices() == 0);
  }
}

TEST_CASE("voices: simultaneous notes at one pitch are separate voices (unison, H5); lookups prefer held, newest (M8)") {
  VoiceConfig cfg;
  Rig one(kSine, cfg, 1, 64), two(kSine, cfg, 1, 64);
  const auto a = one.run(512, 64, {on(3, 1, 220.0f)});
  const auto b = two.run(512, 64, {on(3, 1, 220.0f), on(3, 2, 220.0f)});
  CHECK(two.ve.liveVoices() == 2);
  CHECK(two.ve.laneOf(1) != two.ve.laneOf(2));
  for (size_t t = 0; t < a[0].size(); ++t) REQUIRE(b[0][t] == 2.0f * a[0][t]);
  // Note-off and pitch find their own voice.
  two.run(64, 64, {off(two.time + 1, 1), pitch(two.time + 2, 2, 330.0f)});
  CHECK(two.ve.laneStatus(two.ve.laneOf(1)) == eng::LaneStatus::Released);
  CHECK(two.ve.laneStatus(two.ve.laneOf(2)) == eng::LaneStatus::Held);
  CHECK(two.ve.stats().unmatchedEvents == 0);
  // Reused ids (MIDI-style): a pitch event goes to the newest held voice, not to a releasing tail of the same id.
  VoiceConfig c2;
  Rig r(kProbe, c2, 1, 64);
  r.run(64, 64, {on(0, 7, 220.0f)});
  r.run(64, 64, {off(70, 7), on(80, 7, 330.0f), pitch(100, 7, 440.0f)});
  uint32_t held = eng::kNoSlot, rel = eng::kNoSlot;
  for (uint32_t l = 0; l < r.ve.lanes(); ++l) {
    if (r.ve.laneStatus(l) == eng::LaneStatus::Held) held = l;
    if (r.ve.laneStatus(l) == eng::LaneStatus::Released) rel = l;
  }
  REQUIRE(held != eng::kNoSlot);
  REQUIRE(rel != eng::kNoSlot);
  const float* hz = r.ve.signal(0, eng::VoiceSignal::Hz);
  CHECK(hz[63 * 8 + (held & 7)] == 440.0f);
  CHECK(hz[63 * 8 + (rel & 7)] == 220.0f);
  CHECK(r.ve.laneOf(7) == held);
}

TEST_CASE("voices: voice_last moves to the newest sounding voice when its voice ends (M6, probes/last.pqp)") {
  const char* kLast = R"(
patch Last {
  out o : audio voice
  out y : audio
  o = sine(phasor(voice.hz)) * gate_to_real(voice.gate) * 0.1
  y = voice_last(voice.hz) / 1000
}
)";
  VoiceConfig cfg;
  cfg.silenceMs = 5.0f;
  Rig r(kLast, cfg, 1, 64);
  const auto out = r.run(9600, 64, {on(0, 1, 220.0f), on(4800, 2, 330.0f), off(6000, 2)});
  const auto& y = out.back();
  CHECK(y[4000] == doctest::Approx(0.22f));
  CHECK(y[5500] == doctest::Approx(0.33f));
  CHECK(r.ve.laneOf(2) == eng::kNoSlot);  // ended on silence
  CHECK(y[9599] == doctest::Approx(0.22f));
  CHECK(r.ve.lastLane() == r.ve.laneOf(1));
}

TEST_CASE("voices: event overflow and oversize blocks never leave a stuck note (M7)") {
  SUBCASE("maxEventsPerBlock: the newest note-ons are dropped, every note-off applies") {
    VoiceConfig cfg;
    cfg.maxEventsPerBlock = 4;
    Rig r(kProbe, cfg, 2, 64);
    std::vector<Ev> evs;
    for (uint32_t i = 0; i < 8; ++i) evs.push_back(on(i, i + 1, 100.0f + 10.0f * static_cast<float>(i)));
    for (uint32_t i = 0; i < 8; ++i) evs.push_back(off(20 + i, i + 1));
    r.run(64, 64, evs);
    CHECK(r.ve.stats().droppedEvents == 4);
    CHECK(r.ve.stats().noteOffs == 8);
    for (uint32_t l = 0; l < r.ve.lanes(); ++l) CHECK(r.ve.laneStatus(l) != eng::LaneStatus::Held);
  }
  SUBCASE("an oversize block applies its events and voice ends") {
    VoiceConfig cfg;
    cfg.silenceMs = 1.0f;
    Rig r(kProbe, cfg, 1, 64);
    r.run(64, 64, {on(0, 1, 100.0f), on(1, 2, 200.0f)});
    // A 100-frame block (> maxBlockFrames 64): the image refuses it, the engine still releases note 1.
    r.buf.clear();
    r.buf.push(eng::noteOff(30, 1));
    r.buf.push(eng::noteOn(40, 3, 300.0f, 0.5f));
    eng::ProcessContext ctx;
    ctx.frames = 100;
    ctx.sampleRate = kSr;
    ctx.events = &r.buf.list();
    CHECK(pq::alloc_trap::countRtViolations([&] { r.ve.process(ctx); }) == 0);
    r.time += 100;
    CHECK(r.ve.stats().oversizeBlocks == 1);
    CHECK(r.ve.laneOf(1) == eng::kNoSlot);  // released and silent for 70 frames ≥ 1 ms: ended
    CHECK(r.ve.laneStatus(r.ve.laneOf(3)) == eng::LaneStatus::Held);
    const auto out = r.run(64, 64);
    CHECK(out[r.mixIndex("f")][10] == 500.0f);  // notes 2 and 3 sound in the next normal block
  }
  SUBCASE("random traffic through a tiny EventBuffer: 0 stuck notes") {
    VoiceConfig cfg;
    cfg.silenceMs = 1.0f;
    cfg.maxEventsPerBlock = 6;
    Rig r(kProbe, cfg, eng::voiceGroupsFor(32), 64);
    eng::EventBuffer small(8);
    uint32_t rng = 77, nextId = 1;
    auto rnd = [&](uint32_t n) {
      rng = rng * 1664525u + 1013904223u;
      return (rng >> 8) % n;
    };
    std::vector<uint32_t> held;  // the producer's view: notes it has started and not yet released
    pq::DenormalGuard dg;
    uint64_t rt = 0;
    for (int b = 0; b < 3000; ++b) {
      small.clear();
      const uint32_t n = rnd(20);
      std::vector<NoteEvent> evs;
      for (uint32_t k = 0; k < n; ++k) {
        if (rnd(2) == 0 || held.empty()) {
          evs.push_back(eng::noteOn(rnd(64), nextId, 100.0f + static_cast<float>(rnd(1000)), 0.5f));
          held.push_back(nextId++);
        } else {
          const uint32_t i = rnd(static_cast<uint32_t>(held.size()));
          evs.push_back(eng::noteOff(rnd(64), held[i]));
          held.erase(held.begin() + i);
        }
      }
      if (b == 2999)  // the producer releases everything it still holds
        for (uint32_t id : held) evs.push_back(eng::noteOff(63, id));
      eng::ProcessContext ctx;
      ctx.frames = 64;
      ctx.sampleRate = kSr;
      ctx.events = &small.list();
      rt += pq::alloc_trap::countRtViolations([&] {
        for (const NoteEvent& e : evs) small.push(e);
        r.ve.process(ctx);
      });
    }
    CHECK(rt == 0);
    CHECK(small.dropped() > 0);
    CHECK(small.mergedOffs() > 0);
    CHECK(r.ve.stats().droppedEvents > 0);
    uint32_t stuck = 0;
    for (uint32_t l = 0; l < r.ve.lanes(); ++l) stuck += r.ve.laneStatus(l) == eng::LaneStatus::Held ? 1u : 0u;
    CHECK(stuck == 0);
    MESSAGE("EventBuffer dropped " << small.dropped() << ", merged offs " << small.mergedOffs() << "; engine dropped "
                                   << r.ve.stats().droppedEvents);
  }
}

TEST_CASE("voices: a reused lane's delay line starts silent (O(1) ring reset) and matches a fresh engine (M9)") {
  const char* kLongEcho = R"(
patch LongEcho {
  out y : audio voice
  x = sine(phasor(voice.hz)) * gate_to_real(voice.gate) * 0.2
  e = delay(x + e * 0.7, 20ms, 50ms)
  y = x + e
}
)";
  for (const char* text : {kLongEcho, kEcho}) {
    INFO(text);
    VoiceConfig cfg;
    cfg.silenceDb = -40.0f;  // end note 1 while its ring still holds history
    cfg.silenceMs = 1.0f;
    Rig used(text, cfg, 1, 64);
    used.run(24000, 64, {on(0, 1, 300.0f), off(3000, 1)});
    REQUIRE(used.ve.laneOf(1) == eng::kNoSlot);
    const auto a = used.run(4800, 64, {on(used.time + 17, 2, 450.0f)});
    REQUIRE(used.ve.laneOf(2) == 0);  // the lane note 1 used
    Rig fresh(text, cfg, 1, 64);
    fresh.run(24000, 64);
    const auto b = fresh.run(4800, 64, {on(fresh.time + 17, 2, 450.0f)});
    for (size_t t = 0; t < a[0].size(); ++t) REQUIRE(a[0][t] == b[0][t]);
  }
}

TEST_CASE("voices: compaction respects the ring move budget (M9)") {
  // Random traffic with a per-voice delay line: budget 0 → no moves (counted), the same sound as with moves.
  std::vector<Ev> evs;
  uint32_t rng = 31, id = 1;
  auto rnd = [&](uint32_t n) {
    rng = rng * 1664525u + 1013904223u;
    return (rng >> 8) % n;
  };
  for (int64_t t = 0; t < 2 * 48000; t += 997 + rnd(3000))
    for (uint32_t k = 0, n = 1 + rnd(4); k < n; ++k, ++id) {
      evs.push_back(on(t + rnd(64), id, 80.0f * std::exp2(static_cast<float>(rnd(4800)) / 1200.0f), 0.5f));
      evs.push_back(off(t + 200 + rnd(20000), id));
    }
  std::stable_sort(evs.begin(), evs.end(), [](const Ev& a, const Ev& b) { return a.t < b.t; });
  std::vector<float> out[2];
  for (int k = 0; k < 2; ++k) {
    VoiceConfig cfg;
    cfg.silenceMs = 5.0f;
    cfg.moveBudgetFrames = k == 0 ? 0u : 1u << 20;
    Rig r(kEcho, cfg, eng::voiceGroupsFor(64), 64);
    out[k] = r.run(2 * 48000 + 24000, 64, evs)[0];
    if (k == 0) {
      CHECK(r.ve.stats().voiceMoves == 0);
      CHECK(r.ve.stats().skippedMoves > 0);
    } else {
      CHECK(r.ve.stats().voiceMoves > 5);
    }
  }
  double maxDiff = 0;
  for (size_t t = 0; t < out[0].size(); ++t) maxDiff = std::max(maxDiff, static_cast<double>(std::fabs(out[0][t] - out[1][t])));
  CHECK(maxDiff <= 1e-5);
}

TEST_CASE("voices: the steal fade is a raised cosine; voice_sum inside the patch gets it too (L2, Q61)") {
  VoiceConfig cfg;
  cfg.maxVoices = 1;
  const char* kBoth = R"(
patch Both {
  out y : audio voice
  out g : audio
  y = gate_to_real(voice.gate)
  g = voice_sum(gate_to_real(voice.gate))
}
)";
  Rig r(kBoth, cfg, eng::voiceGroupsFor(1), 64);
  const auto out = r.run(512, 64, {on(0, 1, 100.0f), on(100, 2, 200.0f)});  // note 2 steals note 1 at 100
  const auto& y = out[r.mixIndex("y")];
  const auto& g = out.back();
  const uint32_t N = 144;  // 3 ms
  for (uint32_t k = 0; k <= N + 20; ++k) {
    const double fade = k < N ? 0.5 + 0.5 * std::cos(3.141592653589793 * k / N) : 0.0;
    INFO("k " << k);
    CHECK(y[100 + k] == doctest::Approx(1.0 + fade).epsilon(1e-6));  // the new voice (1) + the fading one
    CHECK(g[100 + k] == doctest::Approx(1.0 + fade).epsilon(1e-6));
  }
  CHECK(g[50] == 1.0f);
}

// TX.bool-real: a bool reaching a real input is its 0 / 1 (infer's gate_to_real): the gate into gain's x, into a
// callee's `in x : real` through a callee's bool `out` (group terminals), and into a global real out (the voices' 0 / 1
// summed). Runs on the interpreter (pq_tests_engine) and on JIT images (pq_tests_jit), with exact values.
TEST_CASE("voices: a gate into a real input is 0 / 1 (gain x, through bool and real terminals, summed into a global out)") {
  VoiceConfig cfg;
  cfg.maxVoices = 2;
  const char* kBoolReal = R"(
patch BoolReal {
  out y : audio voice
  out c : audio voice
  out g : audio
  y = gain(voice.gate, 0.5, start: 1)
  c = Half(Pass(voice.gate))
  g = voice.gate
}
patch Half {
  in x : real
  out h : real
  h = x * 0.25
}
patch Pass {
  in b : bool
  out o : bool
  o = b
}
)";
  Rig r(kBoolReal, cfg, eng::voiceGroupsFor(2), 64, false);
  const auto out = r.run(1024, 64, {on(100, 1, 100.0f), on(300, 2, 200.0f), off(600, 1)});
  const auto& y = out[r.mixIndex("y")];
  const auto& c = out[r.mixIndex("c")];
  const auto& g = out.back();
  CHECK(r.rtViolations == 0);
  for (const size_t t : {size_t{0}, size_t{99}}) {
    CHECK(y[t] == 0.0f);
    CHECK(c[t] == 0.0f);
    CHECK(g[t] == 0.0f);
  }
  for (const size_t t : {size_t{100}, size_t{299}}) {  // one note held
    CHECK(y[t] == 0.5f);
    CHECK(c[t] == 0.25f);
    CHECK(g[t] == 1.0f);
  }
  for (const size_t t : {size_t{300}, size_t{599}}) {  // two
    CHECK(y[t] == 1.0f);
    CHECK(c[t] == 0.5f);
    CHECK(g[t] == 2.0f);
  }
  CHECK(g[600] == 1.0f);  // note 1 released: its gate is low (its voice may still run)
  CHECK(g[1023] == 1.0f);
}

TEST_CASE("voices: the M1 review's H4/H5 renders with the golden FmVoice (acceptance numbers)") {
  std::vector<std::string> skipped;
  auto files = compileFile(fs::path(PQ_TEST_DATA_DIR) / "golden" / "patches" / "fm_voice.pqp", kSr, skipped);
  REQUIRE(files.size() == 2);  // FmVoice, then its adsr (compiled on its own too)
  const float c4 = 261.6256f;
  auto peak = [](const std::vector<float>& v, size_t from, size_t to) {
    float m = 0.0f;
    for (size_t t = from; t < to && t < v.size(); ++t) m = std::max(m, std::fabs(v[t]));
    return m;
  };
  {  // "60@0:0.5 60@0.5:0.5": the second note re-attacks (the decaying envelope ≈ 0.56 before)
    Rig r(files[0], VoiceConfig{}, 2, 128);
    const auto out = r.run(48000, 128, {on(0, 1, c4, 0.75f), off(24000, 1), on(24000, 2, c4, 0.75f), off(47999, 2)});
    CHECK(peak(out[0], 19200, 24000) < 0.6f);
    // BR22.E: a full attack of its own over the first note's tail, sample for sample (before, it took over the ringing
    // voice and its running phases: a peak of 0.69 was all that could be asked).
    Rig first(compileFile(fs::path(PQ_TEST_DATA_DIR) / "golden" / "patches" / "fm_voice.pqp", kSr, skipped)[0], VoiceConfig{}, 2, 128);
    Rig second(compileFile(fs::path(PQ_TEST_DATA_DIR) / "golden" / "patches" / "fm_voice.pqp", kSr, skipped)[0], VoiceConfig{}, 2, 128);
    const auto tail = first.run(48000, 128, {on(0, 1, c4, 0.75f), off(24000, 1)});
    const auto alone = second.run(48000, 128, {on(24000, 2, c4, 0.75f), off(47999, 2)});
    float worst = 0.0f;
    for (size_t t = 0; t < 48000; ++t) worst = std::max(worst, std::fabs(out[0][t] - (tail[0][t] + alone[0][t])));
    CHECK(worst < 1e-6f);
    CHECK(peak(alone[0], 24000, 48000) >= 0.69f);
    CHECK(r.ve.laneOf(1) != r.ve.laneOf(2));  // BR22.E: a voice of its own
  }
  {  // "60@0:1 60@0:1": two lanes, exactly twice the single note
    Rig one(compileFile(fs::path(PQ_TEST_DATA_DIR) / "golden" / "patches" / "fm_voice.pqp", kSr, skipped)[0],
            VoiceConfig{}, 2, 128);
    Rig two(compileFile(fs::path(PQ_TEST_DATA_DIR) / "golden" / "patches" / "fm_voice.pqp", kSr, skipped)[0],
            VoiceConfig{}, 2, 128);
    const auto a = one.run(48000, 128, {on(0, 1, c4, 0.75f)});
    const auto b = two.run(48000, 128, {on(0, 1, c4, 0.75f), on(0, 2, c4, 0.75f)});
    CHECK(two.ve.liveVoices() == 2);
    for (size_t t = 0; t < a[0].size(); ++t) REQUIRE(b[0][t] == 2.0f * a[0][t]);
  }
}

// T1.x-silence (SPEC §7.7): voice end via the tail declarations. A voice whose envelope reports `done` while an echo
// inside it (a voice-level delay line) is still to come keeps sounding for the voice's tail (io().voiceTailFrames:
// the delay line's 60 ms maximum + 3), then ends once its output has stayed silent for that long.
TEST_CASE("voices: a voice with an echo inside rings out its tail after its envelope is done (T1.x-silence)") {
  const char* kEchoDone = R"(
patch EchoDone {
  out y : audio voice mono
  out done : bool voice mono
  target = voice.gate ? 1.0 : 0.0
  env = z1(env + (target - env) * 0.05)
  dry = sine(phasor(voice.hz)) * env * 0.3
  y = dry + delay(dry, 50ms, 60ms) * 0.5
  done = !voice.gate && env < 0.0001
}
)";
  Rig r(kEchoDone, VoiceConfig{}, 1, 64);
  CHECK(r.img->io().voiceTailFrames == 2880 + 3);
  int64_t ended = -1;
  const auto out = r.run(16000, 64, {on(0, 1, 440.0f), off(960, 1)}, [&](int64_t t, uint32_t) {
    if (ended < 0 && r.ve.liveVoices() == 0) ended = t;
  });
  double echo = 0.0;
  for (size_t t = 2400; t < 3300; ++t) echo += static_cast<double>(out[0][t]) * out[0][t];
  CHECK(echo > 1.0);   // the echo of the note, 50 ms on: the voice did not end when its envelope was done
  REQUIRE(ended > 0);  // and it ended: after the echo and a tail's length of silence, not before
  CHECK(ended >= 960 + 2400 + 2883);
  CHECK(ended <= 960 + 2400 + 2883 + 1500);
}

// ---- T7.1: note gain, and pitch / gain ramps as note curves send them -------------------------------------------------

namespace {

Ev gainEv(int64_t t, uint32_t id, float g, uint32_t ramp = 0) { return {t, eng::noteGain(0, id, g, ramp)}; }
Ev onGain(int64_t t, uint32_t id, float hz, float g) {
  Ev e = on(t, id, hz, 1.0f);
  e.e.gain = g;
  return e;
}

// The gate as 0 / 1 per voice (mix `y` = Σ lane gain) and its voice_sum inside the patch (global out `g`).
const char* kGainProbe = R"(
patch GainProbe {
  out y : audio voice
  out g : audio
  y = gate_to_real(voice.gate)
  g = voice_sum(gate_to_real(voice.gate))
}
)";

// A gated sine per voice: silent (and so ended) soon after its note-off.
const char* kGatedSine = R"(
patch GatedSine {
  out y : audio voice
  y = sine(phasor(voice.hz)) * gate_to_real(voice.gate) * 0.3
}
)";

double dbError(double got, double want) { return std::fabs(20.0 * std::log10(got / want)); }

}  // namespace

TEST_CASE("voices: note gain — the note-on's gain, Gain steps and linear ramps within 0.01 dB, blocks 1 / 64 / 512 (T7.1)") {
  // Note gain over time: 0.5 from the onset (10), ramp to 1 over [100, 1100), step to 0.25 at 2000, ramp to 0 over
  // [2500, 3000) (parked until 4000), ramp towards 0.8 over 300 from 4000, replaced at 4100 by a ramp to 0.1 over 1000.
  const double at4100 = 0.8 * 100.0 / 300.0;
  auto expect = [&](int64_t t) -> double {
    if (t < 10) return 0.0;
    if (t < 100) return 0.5;
    if (t < 1100) return 0.5 + 0.5 * static_cast<double>(t - 100) / 1000.0;
    if (t < 2000) return 1.0;
    if (t < 2500) return 0.25;
    if (t < 3000) return 0.25 * (1.0 - static_cast<double>(t - 2500) / 500.0);
    if (t < 4000) return 0.0;
    if (t < 4100) return 0.8 * static_cast<double>(t - 4000) / 300.0;
    if (t < 5100) return at4100 + (0.1 - at4100) * static_cast<double>(t - 4100) / 1000.0;
    return 0.1;
  };
  std::vector<float> ref;
  for (uint32_t block : {1u, 64u, 512u}) {
    INFO("block " << block);
    VoiceConfig cfg;
    Rig r(kGainProbe, cfg, 2, 512);
    const auto out = r.run(6000, block,
                           {onGain(10, 1, 220.0f, 0.5f), gainEv(100, 1, 1.0f, 1000), gainEv(2000, 1, 0.25f),
                            gainEv(2500, 1, 0.0f, 500), gainEv(4000, 1, 0.8f, 300), gainEv(4100, 1, 0.1f, 1000)});
    const auto& y = out[r.mixIndex("y")];
    const auto& g = out.back();
    double worst = 0.0;
    size_t bad = 0;
    for (int64_t t = 0; t < 6000; ++t) {
      const double want = expect(t);
      if (want == 0.0) {
        bad += y[static_cast<size_t>(t)] != 0.0f || g[static_cast<size_t>(t)] != 0.0f ? 1u : 0u;  // parked: exactly 0
      } else {
        worst = std::max({worst, dbError(y[static_cast<size_t>(t)], want), dbError(g[static_cast<size_t>(t)], want)});
      }
    }
    CHECK(bad == 0);
    CHECK(worst <= 0.01);
    CHECK(y[1100] == 1.0f);  // ramps end exactly on their targets
    CHECK(y[1999] == 1.0f);
    CHECK(y[2000] == 0.25f);
    CHECK(y[3000] == 0.0f);
    CHECK(y[5100] == 0.1f);
    CHECK(y[5999] == 0.1f);
    CHECK(r.ve.stats().gainEvents == 5);
    CHECK(r.ve.stats().unmatchedEvents == 0);
    CHECK(r.ve.liveVoices() == 1);  // a parked voice keeps sounding (held)
    CHECK(r.rtViolations == 0);
    if (ref.empty()) ref = y;
    else CHECK(std::memcmp(ref.data(), y.data(), sizeof(float) * y.size()) == 0);  // sample-exact for any block size
    MESSAGE("block " << block << ": worst gain error " << worst << " dB");
  }
}

TEST_CASE("voices: lane gain = steal fade x note gain; a parked voice is stolen without a fade (T7.1)") {
  const uint32_t N = 144;  // 3 ms
  auto fade = [&](uint32_t k) { return k < N ? 0.5 + 0.5 * std::cos(3.141592653589793 * k / N) : 0.0; };
  {  // a constant note gain under the fade
    VoiceConfig cfg;
    cfg.maxVoices = 1;
    Rig r(kGainProbe, cfg, eng::voiceGroupsFor(1), 64);
    const auto out = r.run(512, 64, {onGain(0, 1, 100.0f, 0.5f), on(100, 2, 200.0f)});  // note 2 steals note 1 at 100
    const auto& y = out[r.mixIndex("y")];
    const auto& g = out.back();
    CHECK(y[50] == 0.5f);
    for (uint32_t k = 0; k <= N + 20; ++k) {
      INFO("k " << k);
      CHECK(y[100 + k] == doctest::Approx(1.0 + 0.5 * fade(k)).epsilon(1e-6));
      CHECK(g[100 + k] == doctest::Approx(1.0 + 0.5 * fade(k)).epsilon(1e-6));
    }
  }
  {  // a gain ramp keeps running under the fade
    VoiceConfig cfg;
    cfg.maxVoices = 1;
    Rig r(kGainProbe, cfg, eng::voiceGroupsFor(1), 64);
    const auto out = r.run(512, 64, {onGain(0, 1, 100.0f, 0.5f), gainEv(50, 1, 1.0f, 1000), on(100, 2, 200.0f)});
    const auto& y = out[r.mixIndex("y")];
    for (uint32_t k = 0; k <= N + 20; ++k) {
      INFO("k " << k);
      const double ng = 0.5 + 0.5 * (50.0 + k) / 1000.0;
      CHECK(y[100 + k] == doctest::Approx(1.0 + ng * fade(k)).epsilon(1e-6));
    }
    CHECK(y[400] == 1.0f);  // only the new voice is left
  }
  {  // a parked voice (gain 0): the steal has nothing to fade, and a Gain for the stolen note finds no voice
    VoiceConfig cfg;
    cfg.maxVoices = 1;
    Rig r(kGainProbe, cfg, eng::voiceGroupsFor(1), 64);
    const auto out = r.run(512, 64, {onGain(0, 1, 100.0f, 0.0f), on(100, 2, 200.0f), gainEv(110, 1, 1.0f)});
    const auto& y = out[r.mixIndex("y")];
    for (uint32_t t = 0; t < 100; ++t) CHECK(y[t] == 0.0f);
    for (uint32_t t = 100; t < 512; ++t) CHECK(y[t] == 1.0f);
    CHECK(r.ve.stats().steals == 1);
    CHECK(r.ve.stats().unmatchedEvents == 1);
  }
}

// Two notes with the same onset, pitch and ramps (a unison of a JI object's voices) are the same samples, lane for
// lane, also while compaction moves them to another group; and the interpreter and the JIT (in pq_tests_jit: the rig's
// builder) render them bit-identically.
TEST_CASE("voices: two notes with the same onset and ramps are bit-identical lanes under compaction; interpreter == JIT (T7.1)") {
  // Group 0 fills with 8 notes, the unison pair lands in group 1; 6 of the 8 end, and compaction moves the pair.
  std::vector<Ev> evs;
  for (uint32_t i = 0; i < 8; ++i) evs.push_back(on(0, 10 + i, 110.0f + 7.0f * static_cast<float>(i), 0.5f));
  const float hz = 220.0f;
  const float fifth = static_cast<float>(220.0 * std::exp2(702.0 / 1200.0));
  for (uint32_t id : {1u, 2u}) evs.push_back(onGain(37, id, hz, 0.5f));
  for (uint32_t id : {1u, 2u}) evs.push_back(pitch(37, id, fifth, 3000));
  for (uint32_t id : {1u, 2u}) evs.push_back(gainEv(37, id, 1.0f, 2000));
  for (uint32_t i = 0; i < 6; ++i) evs.push_back(off(300 + 10 * i, 10 + i));
  for (uint32_t id : {1u, 2u}) evs.push_back(pitch(3037, id, hz, 3000));
  for (uint32_t id : {1u, 2u}) evs.push_back(gainEv(3500, id, 0.2f, 1500));
  for (uint32_t id : {1u, 2u}) evs.push_back(off(7000, id));
  std::stable_sort(evs.begin(), evs.end(), [](const Ev& a, const Ev& b) { return a.t < b.t; });

  struct Result {
    std::vector<float> mix, lane[2], gain[2];
    uint64_t moves = 0;
    bool moved = false;
  };
  auto render = [&](bool interpreter) {
    Result res;
    const auto saved = rigImageBuilder();
    if (interpreter) rigImageBuilder() = {};
    VoiceConfig cfg;
    cfg.silenceMs = 5.0f;
    auto r = std::make_unique<Rig>(kGatedSine, cfg, eng::voiceGroupsFor(16), 64);
    rigImageBuilder() = saved;
    const uint32_t slot = r->ve.mixSlot(r->mixIndex("y"));
    uint32_t lanes[2] = {eng::kNoSlot, eng::kNoSlot};  // the lane each note plays the NEXT block in
    uint32_t first[2] = {eng::kNoSlot, eng::kNoSlot};
    uint64_t movesBefore = 0;
    res.mix = r->run(7400, 64, evs, [&](int64_t, uint32_t n) {
      for (int i = 0; i < 2; ++i) {
        uint32_t lane = lanes[i];
        if (lane == eng::kNoSlot) {  // started in this block: where it is now, if nothing moved at the block's end
          lane = r->ve.laneOf(1 + static_cast<uint32_t>(i));
          if (lane != eng::kNoSlot) {
            REQUIRE(r->ve.stats().voiceMoves == movesBefore);
            first[i] = lane;
          }
        }
        if (lane != eng::kNoSlot) {
          const float* o = r->ve.voiceOut(lane >> 3, slot);
          const float* gn = r->ve.gain(lane >> 3);
          for (uint32_t f = 0; f < n; ++f) {
            res.lane[i].push_back(o[f * 8 + (lane & 7u)]);
            res.gain[i].push_back(gn[f * 8 + (lane & 7u)]);
          }
        }
        lanes[i] = r->ve.laneOf(1 + static_cast<uint32_t>(i));
        if (lanes[i] != eng::kNoSlot && first[i] != eng::kNoSlot && (lanes[i] >> 3) != (first[i] >> 3)) res.moved = true;
      }
      movesBefore = r->ve.stats().voiceMoves;
    })[0];
    res.moves = r->ve.stats().voiceMoves;
    CHECK(r->rtViolations == 0);
    CHECK(r->ve.stats().unmatchedEvents == 0);
    CHECK(r->ve.stats().gainEvents == 4);
    CHECK(r->ve.stats().pitchEvents == 4);
    return res;
  };
  const Result a = render(false);
  CHECK(a.moves >= 2);
  CHECK(a.moved);  // the pair changed group mid-glide
  REQUIRE(a.lane[0].size() > 6000);
  REQUIRE(a.lane[0].size() == a.lane[1].size());
  CHECK(std::memcmp(a.lane[0].data(), a.lane[1].data(), sizeof(float) * a.lane[0].size()) == 0);
  CHECK(std::memcmp(a.gain[0].data(), a.gain[1].data(), sizeof(float) * a.gain[0].size()) == 0);
  double energy = 0.0;
  for (float v : a.lane[0]) energy += static_cast<double>(v) * v;
  CHECK(energy > 50.0);
  const Result b = render(true);  // the interpreter
  REQUIRE(b.mix.size() == a.mix.size());
  CHECK(std::memcmp(a.mix.data(), b.mix.data(), sizeof(float) * a.mix.size()) == 0);
  CHECK(std::memcmp(a.lane[0].data(), b.lane[0].data(), sizeof(float) * a.lane[0].size()) == 0);
  CHECK(std::memcmp(a.gain[1].data(), b.gain[1].data(), sizeof(float) * a.gain[1].size()) == 0);
}

TEST_CASE("voices: Gain events at the event-volume limit — the newest are dropped and counted, note-offs never (T7.1)") {
  {  // EventBuffer: a full buffer drops expression events (Pitch, Gain) for a note-off, and an incoming one
    eng::EventBuffer b(3);
    CHECK(b.push(eng::noteGain(0, 1, 0.5f)));
    CHECK(b.push(eng::notePitch(1, 1, 300.0f)));
    CHECK(b.push(eng::noteGain(2, 1, 0.7f, 10)));
    CHECK_FALSE(b.push(eng::noteGain(3, 1, 0.9f)));  // full: the incoming Gain is dropped
    CHECK(b.push(eng::noteOff(3, 1)));               // full: the newest expression event (the Gain at 2) makes room
    CHECK(b.dropped() == 2);
    const eng::EventList& l = b.list();
    REQUIRE(l.count == 3);
    CHECK(l.events[0].kind == eng::NoteEventKind::Gain);
    CHECK(l.events[1].kind == eng::NoteEventKind::Pitch);
    CHECK(l.events[2].kind == eng::NoteEventKind::NoteOff);
  }
  VoiceConfig cfg;
  cfg.maxEventsPerBlock = 16;
  Rig r(kGainProbe, cfg, 2, 64);
  std::vector<Ev> evs;
  for (uint32_t i = 0; i < 8; ++i) evs.push_back(on(0, 1 + i, 100.0f + static_cast<float>(i)));
  // Block 2 (frames 128..191): 40 Gain events (5 per note; only the first 16 fit) and every note-off after them.
  for (uint32_t k = 0; k < 5; ++k)
    for (uint32_t i = 0; i < 8; ++i) evs.push_back(gainEv(130 + k, 1 + i, 0.1f * static_cast<float>(k + 1)));
  for (uint32_t i = 0; i < 8; ++i) evs.push_back(off(150, 1 + i));
  const auto out = r.run(512, 64, evs);
  const auto& y = out[r.mixIndex("y")];
  CHECK(r.ve.stats().gainEvents == 16);
  CHECK(r.ve.stats().droppedEvents == 24);
  CHECK(r.ve.stats().noteOffs == 8);
  CHECK(y[120] == 8.0f);
  CHECK(y[131] == doctest::Approx(8 * 0.2).epsilon(1e-6));  // the two rounds that fit: 0.1, then 0.2
  CHECK(y[149] == doctest::Approx(8 * 0.2).epsilon(1e-6));
  CHECK(y[150] == 0.0f);  // every note-off was applied (the gate is the output)
  for (uint32_t l = 0; l < r.ve.lanes(); ++l) CHECK(r.ve.laneStatus(l) != eng::LaneStatus::Held);
  CHECK(r.rtViolations == 0);
}

// ---- T7.7: Sync — a voice becomes a clone of another one (phase-locked unisons) ----------------------------------------

namespace {

Ev syncEv(int64_t t, uint32_t id, uint32_t source) { return {t, eng::noteSync(0, id, source)}; }
Ev gainIf(int64_t t, uint32_t id, float g, uint32_t source) { return {t, eng::noteGainIfSynced(0, id, g, source)}; }

// A JI merge and split as the lowering sends it: note 2 (a fifth above, started later: another phase) glides onto
// note 1 while its gain falls to 0, is Synced to it at 5000 with both stepping to 1/2, and leaves again at 9000 (the
// keeper steps to 1, the leaving voice to 0 and rises as it glides away).
std::vector<Ev> mergeSplit(bool second) {
  std::vector<Ev> evs = {on(0, 1, 220.0f, 1.0f)};
  if (second) {
    evs.push_back(on(500, 2, 330.0f, 1.0f));
    evs.push_back(pitch(1000, 2, 220.0f, 4000));
    evs.push_back(gainEv(1000, 2, 0.0f, 4000));
    evs.push_back(syncEv(5000, 2, 1));
    evs.push_back(gainIf(5000, 1, 0.5f, 1));
    evs.push_back(gainIf(5000, 2, 0.5f, 1));
    evs.push_back(gainEv(9000, 1, 1.0f));
    evs.push_back(gainEv(9000, 2, 0.0f));
    evs.push_back(pitch(9000, 2, 330.0f, 4000));
    evs.push_back(gainEv(9000, 2, 1.0f, 4000));
    evs.push_back(off(14000, 2));
  }
  evs.push_back(off(14000, 1));
  return evs;
}

struct SyncRun {
  std::vector<float> mix;
  bool identical = true;     // the two lanes' outputs, bit for bit, in every whole block inside [5200, 8900)
  uint32_t compared = 0;
  eng::VoiceStats stats;
  uint64_t rt = 0;
};
SyncRun runMergeSplit(const char* patch, bool second, uint32_t budget, uint32_t block, bool interpreter) {
  const auto saved = rigImageBuilder();
  if (interpreter) rigImageBuilder() = {};
  VoiceConfig cfg;
  cfg.silenceMs = 5.0f;
  cfg.moveBudgetFrames = budget;
  auto r = std::make_unique<Rig>(patch, cfg, eng::voiceGroupsFor(16), block);
  rigImageBuilder() = saved;
  const uint32_t slot = r->ve.mixSlot(0);
  SyncRun out;
  out.mix = r->run(15000, block, mergeSplit(second), [&](int64_t t, uint32_t n) {
    if (!second || t < 5200 || t + n > 8900) return;
    const uint32_t a = r->ve.laneOf(1), b = r->ve.laneOf(2);
    REQUIRE(a != eng::kNoSlot);
    REQUIRE(b != eng::kNoSlot);
    const float* oa = r->ve.voiceOut(a >> 3, slot);
    const float* ob = r->ve.voiceOut(b >> 3, slot);
    for (uint32_t f = 0; f < n; ++f)
      out.identical = out.identical && std::bit_cast<uint32_t>(oa[f * 8 + (a & 7u)]) == std::bit_cast<uint32_t>(ob[f * 8 + (b & 7u)]);
    out.compared += n;
  })[0];
  out.stats = r->ve.stats();
  out.rt = r->rtViolations;
  return out;
}

double worstDiff(const std::vector<float>& a, const std::vector<float>& b, size_t from, size_t to) {
  double worst = 0.0;
  for (size_t i = from; i < to; ++i) worst = std::max(worst, static_cast<double>(std::fabs(a[i] - b[i])));
  return worst;
}

}  // namespace

TEST_CASE("voices: Sync — a parked voice becomes its keeper's lane and both step to 1/2 at one frame: the sum is the keeper, the lanes are bit-identical; interpreter == JIT (T7.7)") {
  for (const char* patch : {kGatedSine, kEcho}) {  // kEcho: a delay line per voice (its ring is copied)
    CAPTURE(patch);
    const SyncRun keeper = runMergeSplit(patch, false, 32768, 64, false);
    for (uint32_t block : {64u, 1u, 512u}) {
      CAPTURE(block);
      const SyncRun m = runMergeSplit(patch, true, 32768, block, false);
      CHECK(m.rt == 0);
      CHECK(m.stats.syncs == 1);
      CHECK(m.stats.refusedSyncs == 0);
      CHECK(m.stats.skippedGains == 0);
      CHECK(m.stats.unmatchedEvents == 0);
      CHECK(m.stats.droppedEvents == 0);
      CHECK(m.identical);
      CHECK(m.compared > 2000);
      // From the merge's end (the merging voice is at 0 from 5000; the steps come at the next block) to the split:
      // two identical lanes at 1/2 are the keeper alone, sample for sample — no jump at the Sync, none at the split.
      CHECK(worstDiff(m.mix, keeper.mix, 5000, 9001) <= 1e-6);
      double peak = 0.0;
      for (size_t i = 5000; i < 9000; ++i) peak = std::max(peak, static_cast<double>(std::fabs(keeper.mix[i])));
      CHECK(peak > 0.1);
      // After the split the second voice is back (the sum differs from the keeper alone).
      CHECK(worstDiff(m.mix, keeper.mix, 12000, 13900) > 0.05);
    }
    const SyncRun jit = runMergeSplit(patch, true, 32768, 64, false), interp = runMergeSplit(patch, true, 32768, 64, true);
    REQUIRE(jit.mix.size() == interp.mix.size());
    CHECK(std::memcmp(jit.mix.data(), interp.mix.data(), sizeof(float) * jit.mix.size()) == 0);
    CHECK(interp.identical);
  }
}

TEST_CASE("voices: a refused Sync is counted and changes nothing — the merging voice stays parked, the keeper keeps its level (T7.7)") {
  // Budget 0 with a delay line per voice: the ring copy does not fit. The conditional steps are dropped with it.
  const SyncRun keeper = runMergeSplit(kEcho, false, 0, 64, false);
  const SyncRun m = runMergeSplit(kEcho, true, 0, 64, false);
  CHECK(m.rt == 0);
  CHECK(m.stats.syncs == 0);
  CHECK(m.stats.refusedSyncs == 1);
  CHECK(m.stats.skippedGains == 2);
  CHECK(worstDiff(m.mix, keeper.mix, 5000, 9001) <= 1e-6);  // parked: the keeper alone, through the split's steps
  CHECK(worstDiff(m.mix, keeper.mix, 12000, 13900) > 0.05);  // and the voice comes back on the split
  // A source that is not sounding: refused too; a conditional step without any Sync of its key is dropped.
  VoiceConfig cfg;
  Rig r(kGainProbe, cfg, 2, 64);
  std::vector<Ev> evs = {on(0, 1, 220.0f), on(0, 2, 330.0f), syncEv(100, 2, 77), gainIf(100, 2, 0.25f, 77),
                         gainIf(300, 1, 0.25f, 1), gainEv(500, 2, 0.5f)};
  const auto out = r.run(1024, 64, evs);
  CHECK(r.ve.stats().refusedSyncs == 1);
  CHECK(r.ve.stats().skippedGains == 2);
  CHECK(out[r.mixIndex("y")][400] == 2.0f);
  CHECK(out[r.mixIndex("y")][600] == 1.5f);  // later events of the lane are applied as ever
  CHECK(r.rtViolations == 0);
}

TEST_CASE("voices: a conditional step waits for the next block with the lane's later events in order; Sync events count against the event limit (T7.7)") {
  VoiceConfig cfg;
  Rig r(kGainProbe, cfg, 2, 64);
  // Block 1 (64..127): Sync 2 <- 1 and both to 0.5 at frame 70; a plain ramp of note 2 at 80 must follow its step.
  std::vector<Ev> evs = {on(0, 1, 220.0f), on(0, 2, 220.0f), syncEv(70, 2, 1), gainIf(70, 1, 0.5f, 1), gainIf(70, 2, 0.5f, 1),
                         gainEv(80, 2, 1.0f, 64)};
  const auto y = r.run(512, 64, evs)[r.mixIndex("y")];
  CHECK(y[127] == 2.0f);  // nothing moved inside the block of the Sync
  CHECK(y[128] == 1.0f);  // both stepped at frame 0 of the next block
  CHECK(y[128 + 32] == doctest::Approx(0.5 + 0.75).epsilon(1e-5));  // the ramp started after the step
  CHECK(y[128 + 64] == doctest::Approx(1.5).epsilon(1e-6));
  CHECK(r.ve.stats().syncs == 1);
  CHECK(r.rtViolations == 0);
  eng::EventBuffer b(2);
  CHECK(b.push(eng::noteSync(0, 2, 1)));
  CHECK(b.push(eng::noteGainIfSynced(0, 2, 0.5f, 1)));
  CHECK_FALSE(b.push(eng::noteSync(1, 3, 1)));  // an expression event: dropped when the buffer is full
  CHECK(b.push(eng::noteOff(1, 2)));            // … and the newest one makes room for a note-off
  CHECK(b.list().events[0].kind == eng::NoteEventKind::Sync);
  CHECK(b.list().events[1].kind == eng::NoteEventKind::NoteOff);
}

// ---- AP.3: glide shapes (NoteEvent::rampShape / rampBend) -----------------------------------------------------------

namespace {

double shapeOf(eng::RampShape s, int8_t bend, double u) {
  switch (s) {
    case eng::RampShape::Exponential: {
      const double k = bend / 16.0;
      return (1.0 - std::exp(-k * u)) / (1.0 - std::exp(-k));
    }
    case eng::RampShape::SCurve: return u * u * (3.0 - 2.0 * u);
    case eng::RampShape::Overshoot: {
      const double a = 4.0 * std::fabs(static_cast<double>(bend)) / 127.0, x = u - 1.0;
      return 1.0 + (a + 1.0) * x * x * x + a * x * x;
    }
    default: return u;
  }
}

Ev shaped(int64_t t, uint32_t id, float hz, uint32_t ramp, eng::RampShape s, int8_t bend) {
  return {t, eng::notePitch(0, id, hz, ramp, s, bend)};
}

}  // namespace

TEST_CASE("voices (AP.3): glide shapes — Exponential / S-curve / Overshoot follow their curve in cents; exact ends") {
  const eng::RampShape shapes[] = {eng::RampShape::Exponential, eng::RampShape::SCurve, eng::RampShape::Overshoot};
  for (const int8_t bend : {int8_t{64}, int8_t{-100}, int8_t{127}}) {
    for (const eng::RampShape s : shapes) {
      CAPTURE(static_cast<int>(s));
      CAPTURE(static_cast<int>(bend));
      VoiceConfig cfg;
      Rig r(kProbe, cfg, 1);
      const auto out = r.run(400, 64, {on(10, 1, 200.0f), shaped(50, 1, 400.0f, 100, s, bend), pitch(300, 1, 300.0f)});
      CHECK(r.rtViolations == 0);
      const auto& f = out[r.mixIndex("f")];
      const auto& c = out[r.mixIndex("c")];
      const double c0 = 1200.0 * std::log2(200.0 / cfg.referenceHz);
      CHECK(f[50] == 200.0f);   // starts at the current pitch
      CHECK(f[150] == 400.0f);  // reaches the target exactly
      CHECK(f[299] == 400.0f);
      CHECK(f[300] == 300.0f);
      for (uint32_t n = 0; n < 100; ++n) {
        const double sv = shapeOf(s, bend, n / 100.0);
        CHECK(c[50 + n] == doctest::Approx(c0 + 1200.0 * sv).epsilon(1e-6));
        CHECK(f[50 + n] == doctest::Approx(200.0 * std::exp2(sv)).epsilon(2e-7));
      }
      if (s == eng::RampShape::Overshoot) {
        const double a = 4.0 * std::fabs(static_cast<double>(bend)) / 127.0;
        const double peak = 4.0 * a * a * a / (27.0 * (a + 1.0) * (a + 1.0));  // of the 1200-cent interval
        double top = 0.0;
        for (uint32_t t = 50; t <= 150; ++t) top = std::max(top, static_cast<double>(c[t]) - c0);
        CHECK(top - 1200.0 == doctest::Approx(1200.0 * peak).epsilon(5e-3));
        CHECK(top > 1200.0);
      } else if (s == eng::RampShape::Exponential && bend < 0) {
        for (uint32_t t = 51; t <= 150; ++t) CHECK(f[t] > f[t - 1]);  // slow then fast, still monotonic
        CHECK(c[100] - c0 < 600.0);
      } else {
        for (uint32_t t = 51; t <= 150; ++t) CHECK(f[t] > f[t - 1]);
        if (s == eng::RampShape::Exponential) CHECK(c[100] - c0 > 600.0);  // fast then settling
      }
    }
  }
}

TEST_CASE("voices (AP.3): a Linear glide is bit-identical with or without a shape byte; shapes at block sizes 32 / 64 / 512 / 37") {
  {
    VoiceConfig cfg;
    Rig a(kProbe, cfg, 1), b(kProbe, cfg, 1);
    const auto x = a.run(400, 64, {on(10, 1, 200.0f), pitch(50, 1, 433.0f, 177), pitch(120, 1, 150.0f, 90)});
    const auto y = b.run(400, 64, {on(10, 1, 200.0f), shaped(50, 1, 433.0f, 177, eng::RampShape::Linear, 77),
                                   shaped(120, 1, 150.0f, 90, eng::RampShape::Exponential, 0)});  // k = 0: Linear
    CHECK(x[a.mixIndex("f")] == y[b.mixIndex("f")]);
    CHECK(x[a.mixIndex("c")] == y[b.mixIndex("c")]);
  }
  for (const eng::RampShape s : {eng::RampShape::Linear, eng::RampShape::Exponential, eng::RampShape::SCurve,
                                 eng::RampShape::Overshoot}) {
    CAPTURE(static_cast<int>(s));
    // A glide across many block boundaries, replaced mid-way by another one (it starts from the current value).
    const std::vector<Ev> evs = {on(5, 1, 220.0f), shaped(40, 1, 500.0f, 1000, s, 90), shaped(700, 1, 180.0f, 333, s, -40)};
    std::vector<float> ref;
    for (const uint32_t block : {32u, 64u, 512u, 37u}) {
      CAPTURE(block);
      VoiceConfig cfg;
      Rig r(kProbe, cfg, 1, 512);
      const auto out = r.run(1200, block, evs);
      CHECK(r.rtViolations == 0);
      const auto& f = out[r.mixIndex("f")];
      CHECK(f[1033] == 180.0f);
      if (ref.empty()) ref = f;
      else CHECK(f == ref);
    }
  }
}

TEST_CASE("voices (AP.3): an arp's Into glide sampled from the VoiceEngine's Hz buffer, at block sizes 32 / 64 / 512 / 37") {
  eng::ArpParams p;
  p.rate = {true, 1, 16, 1, 1, 125.0f};  // stopped transport: steps of 6000 from the first note-on
  p.into.step = true;   // AR.2: from the previous step
  p.into.time = 0.32f;  // 960 of the 3000-frame note
  p.into.curve = 0.5f;  // (shape Curve: exponential)
  std::vector<float> ref;
  for (const uint32_t block : {32u, 64u, 512u, 37u}) {
    CAPTURE(block);
    // The arp's events at this block size (a Free clock: no segments), then the voices at the same block size.
    eng::ArpCore arp;
    eng::EventBuffer in(64), outBuf(256);
    std::vector<Ev> evs;
    uint64_t arpRt = 0;
    for (int64_t T = 0; T < 14000; T += block) {
      in.clear();
      if (T == 0) {
        in.push(eng::noteOn(0, 1, 200.0f, 0.8f));
        in.push(eng::noteOn(0, 2, 300.0f, 0.8f));
      }
      eng::NoteStageBlock b;
      b.time = T;
      b.frames = static_cast<uint32_t>(std::min<int64_t>(block, 14000 - T));
      b.clock.sampleRate = kSr;
      outBuf.clear();
      arpRt += pq::alloc_trap::countRtViolations([&] { arp.process(p, b, in.list(), outBuf); });
      for (uint32_t i = 0; i < outBuf.size(); ++i) evs.push_back({T + outBuf.list().events[i].frame, outBuf.list().events[i]});
    }
    CHECK(arpRt == 0);
    VoiceConfig cfg;
    Rig r(kProbe, cfg, 1, 512);
    const auto out = r.run(14000, block, evs);
    CHECK(r.rtViolations == 0);
    const auto& f = out[r.mixIndex("f")];
    CHECK(f[0] == 200.0f);
    CHECK(f[6000] == 200.0f);  // step 2 starts at step 1's pitch …
    CHECK(f[6000 + 960] == 300.0f);  // … and reaches its own exactly
    for (uint32_t t = 6001; t <= 6960; ++t) CHECK(f[t] > f[t - 1]);
    CHECK(f[6480] == doctest::Approx(200.0 * std::exp2(std::log2(1.5) * shapeOf(eng::RampShape::Exponential, 64, 0.5))).epsilon(1e-6));
    CHECK(f[12000] == 300.0f);  // step 3 (200 Hz) glides down from 300
    CHECK(f[12960] == 200.0f);
    // The glides sample for sample at every block size (outside them a released voice ends on block-peak silence,
    // which is block-granular by design).
    std::vector<float> glides(f.begin() + 6000, f.begin() + 7000);
    glides.insert(glides.end(), f.begin() + 12000, f.begin() + 13000);
    if (ref.empty()) ref = glides;
    else CHECK(glides == ref);
  }
}

// AP.10: the arp's events over a free clock at block size `block` (two held notes 200 / 300 Hz at frame 0), then the
// voices' Hz probe at the same block size.
std::vector<float> arpVoiceHz(const eng::ArpParams& p, uint32_t block, int64_t frames) {
  eng::ArpCore arp;
  eng::EventBuffer in(64), outBuf(256);
  std::vector<Ev> evs;
  for (int64_t T = 0; T < frames; T += block) {
    in.clear();
    if (T == 0) {
      in.push(eng::noteOn(0, 1, 200.0f, 0.8f));
      in.push(eng::noteOn(0, 2, 300.0f, 0.8f));
    }
    eng::NoteStageBlock b;
    b.time = T;
    b.frames = static_cast<uint32_t>(std::min<int64_t>(block, frames - T));
    b.clock.sampleRate = kSr;
    outBuf.clear();
    CHECK(pq::alloc_trap::countRtViolations([&] { arp.process(p, b, in.list(), outBuf); }) == 0);
    for (uint32_t i = 0; i < outBuf.size(); ++i) evs.push_back({T + outBuf.list().events[i].frame, outBuf.list().events[i]});
  }
  VoiceConfig cfg;
  Rig r(kProbe, cfg, 1, 512);
  const auto out = r.run(static_cast<uint32_t>(frames), block, evs);
  return out[r.mixIndex("f")];
}

TEST_CASE("voices (AP.10): an arp's Into and Out glides each with their own time / shape / bend, sampled") {
  // The shared formula (note_events.h rampShapeAt) is the one written out in shapeOf.
  for (const eng::RampShape s : {eng::RampShape::Linear, eng::RampShape::Exponential, eng::RampShape::SCurve,
                                 eng::RampShape::Overshoot})
    for (const int8_t bend : {int8_t{-90}, int8_t{40}, int8_t{127}})
      for (const double u : {0.0, 0.25, 0.5, 0.9, 1.0})
        CHECK(eng::rampShapeAt(s, bend, u) == doctest::Approx(s == eng::RampShape::Linear ? u : shapeOf(s, bend, u)).epsilon(1e-12));
  eng::ArpParams base;
  base.rate = {true, 1, 16, 1, 1, 125.0f};  // stopped transport: steps of 6000 from the first note-on, gate 3000
  const double up = std::log2(1.5);
  SUBCASE("Into only: Step, Exponential, 960 frames; no Out") {
    eng::ArpParams p = base;
    p.into = {0.0f, true, 0.32f, 0.5f, eng::ArpGlideShape::Curve};
    p.out.shape = eng::ArpGlideShape::Spring;  // (Out is off: its shape changes nothing)
    for (const uint32_t block : {64u, 37u}) {
      const auto f = arpVoiceHz(p, block, 9000);
      CHECK(f[6000] == 200.0f);
      CHECK(f[6480] == doctest::Approx(200.0 * std::exp2(up * shapeOf(eng::RampShape::Exponential, 64, 0.5))).epsilon(1e-6));
      CHECK(f[6960] == 300.0f);
      CHECK(f[8990] == 300.0f);  // held to the gate's end
    }
  }
  SUBCASE("Out only: Step, Overshoot (bend 0.6), 480 frames over the gate's end; no Into") {
    eng::ArpParams p = base;
    p.out = {0.0f, true, 0.16f, 0.6f, eng::ArpGlideShape::Spring};
    p.into.shape = eng::ArpGlideShape::S;  // (Into is off)
    for (const uint32_t block : {64u, 37u}) {
      const auto f = arpVoiceHz(p, block, 3200);
      CHECK(f[0] == 200.0f);
      CHECK(f[2520] == 200.0f);  // the Out glide starts 480 before the gate's end (3000)
      CHECK(f[2760] == doctest::Approx(200.0 * std::exp2(up * shapeOf(eng::RampShape::Overshoot, 76, 0.5))).epsilon(1e-6));
      CHECK(f[2999] == doctest::Approx(200.0 * std::exp2(up * shapeOf(eng::RampShape::Overshoot, 76, 479.0 / 480.0))).epsilon(1e-6));
    }
  }
  SUBCASE("both: Into Exponential 960, Out Offset −200 cents S-curve 480 (in cents) on the same step") {
    eng::ArpParams p = base;
    p.into = {0.0f, true, 0.32f, 0.5f, eng::ArpGlideShape::Curve};
    p.out = {-200.0f, false, 0.16f, -1.0f, eng::ArpGlideShape::S};
    for (const uint32_t block : {64u, 37u}) {
      const auto f = arpVoiceHz(p, block, 9000);
      CHECK(f[6480] == doctest::Approx(200.0 * std::exp2(up * shapeOf(eng::RampShape::Exponential, 64, 0.5))).epsilon(1e-6));
      CHECK(f[8520] == 300.0f);  // the hold, then Out over the last 480 frames of the gate (9000)
      CHECK(f[8760] == doctest::Approx(300.0 * std::exp2(-200.0 / 1200.0 * 0.5)).epsilon(1e-6));
    }
  }
}

TEST_CASE("voices (AP.11): an arp's Into / Out Time as a % of the note, past 100 %, overlapping (added), sampled") {
  eng::ArpParams base;
  base.rate = {true, 1, 16, 1, 1, 125.0f};  // steps of 6000 from the first note-on (200, 300, …), gate 3000
  const double up = std::log2(1.5);
  SUBCASE("Into Step Linear 50 %: arrived by the note's end; 150 %: still partway there") {
    eng::ArpParams p = base;
    p.into = {0.0f, true, 0.5f, 0.0f, eng::ArpGlideShape::Curve};
    for (const uint32_t block : {64u, 37u}) {
      const auto f = arpVoiceHz(p, block, 9000);
      CHECK(f[7500] == 300.0f);
      CHECK(f[8999] == 300.0f);
    }
    p.into.time = 1.5f;  // 4500 frames from 6000
    for (const uint32_t block : {64u, 37u}) {
      const auto f = arpVoiceHz(p, block, 9000);
      CHECK(f[8999] == doctest::Approx(200.0 * std::exp2(up * 2999.0 / 4500.0)).epsilon(1e-5));
      CHECK(f[8999] < 290.0f);
    }
  }
  SUBCASE("Out Step Linear 150 %: the note begins a third of the way toward the next step") {
    eng::ArpParams p = base;
    p.out = {0.0f, true, 1.5f, 0.0f, eng::ArpGlideShape::Curve};  // 4500 ending at 3000: from −1500
    for (const uint32_t block : {64u, 37u}) {
      const auto f = arpVoiceHz(p, block, 3000);
      CHECK(f[0] == doctest::Approx(200.0 * std::exp2(up / 3.0)).epsilon(1e-6));
      CHECK(f[1500] == doctest::Approx(200.0 * std::exp2(up * 2.0 / 3.0)).epsilon(1e-5));
      CHECK(f[2999] == doctest::Approx(200.0 * std::exp2(up * 4499.0 / 4500.0)).epsilon(1e-5));
    }
  }
  SUBCASE("Into and Out overlapping add: Offsets −300 ¢ / +200 ¢, 60 % each (Linear exact; S-curve / Exponential)") {
    eng::ArpParams p = base;
    p.into = {-300.0f, false, 0.6f, 0.0f, eng::ArpGlideShape::Curve};  // [0, 1800)
    p.out = {200.0f, false, 0.6f, 0.0f, eng::ArpGlideShape::Curve};    // [1200, 3000)
    auto want = [&](int t, eng::RampShape si, eng::RampShape so, int8_t kb) {
      const double c = (t < 1800 ? -300.0 * (1.0 - eng::rampShapeAt(si, 0, t / 1800.0)) : 0.0) +
                       (t >= 1200 ? 200.0 * eng::rampShapeAt(so, kb, (t - 1200) / 1800.0) : 0.0);
      return 200.0 * std::exp2(c / 1200.0);
    };
    for (const uint32_t block : {64u, 37u})
      for (const int t : {0, 600, 1200, 1500, 1799, 2400, 2999}) {
        CAPTURE(t);
        const auto f = arpVoiceHz(p, block, 3000);
        CHECK(f[t] == doctest::Approx(want(t, eng::RampShape::Linear, eng::RampShape::Linear, 0)).epsilon(1e-5));
      }
    p.into.shape = eng::ArpGlideShape::S;
    p.out.curve = 0.5f;  // (Curve: exponential)
    const int8_t kb = eng::rampBendOf(0.5f);
    std::vector<float> ref;
    for (const uint32_t block : {64u, 37u, 512u}) {
      const auto f = arpVoiceHz(p, block, 3000);
      for (int t = 0; t < 3000; t += 50) {
        CAPTURE(t);  // linear-in-cents pieces (32 over the shorter curve): within 0.75 ¢ of the summed curves
        CHECK(std::fabs(1200.0 * std::log2(f[t] / want(t, eng::RampShape::SCurve, eng::RampShape::Exponential, kb))) < 0.75);
      }
      if (ref.empty()) ref.assign(f.begin(), f.begin() + 3000);
      else CHECK(std::equal(ref.begin(), ref.end(), f.begin()));
    }
  }
}

// ---- OP.9: a group's glides walked as rows (8 lanes per frame), 2^x by an inline polynomial --------------------------

namespace {

// The glide walk as it was before OP.9, one voice, one frame per step(): the scalar reference (std::exp2 / the
// per-sample recursions of the Linear and Exponential shapes).
struct ScalarGlideRef {
  struct G {
    int64_t t;
    uint32_t len;
    float target;
    int8_t bend;
  };
  std::vector<G> glides;
  size_t next = 0;
  eng::RampShape shape = eng::RampShape::Linear;
  double ref = 440.0;
  double h = 0.0, c = 0.0, target = 0.0, tc = 0.0;
  double mul = 1.0, step = 0.0, c0 = 0.0, dc = 0.0, hz0 = 0.0, a = 0.0, em = 1.0, ex = 1.0;
  uint32_t len = 0, left = 0;
  float scale = 1.0f;  // the glide's size in cents (the tolerance of its cents)
  bool gliding = false, landed = false;

  void start(float hz) {
    h = hz;
    c = 1200.0 * std::log2(static_cast<double>(hz) / ref);
  }
  // The values of frame t (hz, cents); `gliding`: inside a glide; `landed`: the first frame on the target.
  std::pair<float, float> step1(int64_t t) {
    landed = false;
    if (next < glides.size() && glides[next].t == t) {
      const G& g = glides[next++];
      target = g.target;
      tc = 1200.0 * std::log2(target / ref);
      len = left = g.len;
      scale = static_cast<float>(std::max({1.0, std::fabs(c), std::fabs(tc)}));
      const double r = static_cast<double>(len);
      if (shape == eng::RampShape::Linear) {
        mul = std::pow(target / h, 1.0 / r);
        step = (tc - c) / r;
      } else {
        c0 = c;
        dc = tc - c0;
        hz0 = h;
        if (shape == eng::RampShape::Exponential) {
          const double k = static_cast<double>(g.bend) / 16.0;
          a = 1.0 / (1.0 - std::exp(-k));
          em = std::exp(-k / r);
          ex = 1.0;
        } else {
          a = eng::rampOvershootA(g.bend);
        }
      }
    }
    const std::pair<float, float> v{static_cast<float>(h), static_cast<float>(c)};
    gliding = left > 0;
    if (left > 0) {
      if (--left == 0) {
        h = target;
        c = tc;
        landed = true;  // (of the next frame)
      } else if (shape == eng::RampShape::Linear) {
        h *= mul;
        c += step;
      } else {
        double s;
        if (shape == eng::RampShape::Exponential) {
          ex *= em;
          s = (1.0 - ex) * a;
        } else {
          const double u = static_cast<double>(len - left) / static_cast<double>(len);
          s = shape == eng::RampShape::SCurve ? eng::rampSCurve(u) : eng::rampOvershoot(u, a);
        }
        c = c0 + dc * s;
        h = hz0 * std::exp2(dc / 1200.0 * s);
      }
    }
    return v;
  }
};

}  // namespace

// The requirement of OP.9 (Q?-OP.6-a, decided: bits may move, pitch may not): every float32 Hz of a glide within
// 1 ulp of the scalar walk, over the audible range, every shape and bend, glide lengths 1 … 20000 frames, glides
// replaced mid-way, ops at every frame of a block; the frame after a glide exactly the target. Only 2^x changed:
// a Linear glide (no 2^x) and every shape's cents keep their bits.
TEST_CASE("voices (OP.9): vector glides within 1 float ulp of the scalar walk, 10^7 points per shape; exact ends" *
          doctest::test_suite("slow")) {
  constexpr uint32_t kVoices = 64, kFrames = 176000, kBlockFrames = 64;
  for (const eng::RampShape s : {eng::RampShape::Linear, eng::RampShape::Exponential, eng::RampShape::SCurve,
                                 eng::RampShape::Overshoot}) {
    CAPTURE(static_cast<int>(s));
    VoiceConfig cfg;
    cfg.maxVoices = kVoices;
    Rig r(kProbe, cfg, eng::voiceGroupsFor(kVoices), kBlockFrames);
    uint32_t rng = 12345u + static_cast<uint32_t>(s);
    auto rnd = [&] {
      rng = rng * 1664525u + 1013904223u;
      return rng >> 8;  // 24 bits
    };
    auto audible = [&] { return static_cast<float>(16.0 * std::exp2(rnd() / 16777216.0 * std::log2(20000.0 / 16.0))); };
    std::vector<ScalarGlideRef> refs(kVoices);
    std::vector<Ev> evs;
    for (uint32_t v = 0; v < kVoices; ++v) {
      ScalarGlideRef& g = refs[v];
      g.shape = s;
      g.ref = cfg.referenceHz;
      const float hz0 = audible();
      g.start(hz0);
      evs.push_back(on(0, v + 1, hz0));
      for (int64_t t = 1 + rnd() % 64; t < kFrames;) {
        const uint32_t len = rnd() % 2 ? 1 + rnd() % 300 : 300 + rnd() % 19700;
        int8_t bend = static_cast<int8_t>(static_cast<int>(rnd() % 255) - 127);
        if (bend == 0) bend = 1;  // (Exponential with bend 0 is the Linear walk)
        g.glides.push_back({t, len, audible(), bend});
        // One glide in eight is replaced before it ends; the others hold 0 … 69 frames on their target.
        t += rnd() % 8 == 0 ? 1 + rnd() % len : len + rnd() % 70;
      }
      for (const auto& gl : g.glides) evs.push_back(shaped(gl.t, v + 1, gl.target, gl.len, s, gl.bend));
    }
    std::stable_sort(evs.begin(), evs.end(), [](const Ev& a, const Ev& b) { return a.t < b.t; });

    std::vector<uint32_t> lane(kVoices, 0);
    uint64_t points = 0, differing = 0, tooFar = 0, centsOff = 0, badEnds = 0, ends = 0;  // (centsOff: any bit)
    uint32_t maxUlp = 0;
    double maxCents = 0.0;
    r.run(kFrames, kBlockFrames, evs, [&](int64_t time, uint32_t n) {
      if (time == 0)
        for (uint32_t v = 0; v < kVoices; ++v) lane[v] = r.ve.laneOf(v + 1);
      for (uint32_t v = 0; v < kVoices; ++v) {
        const uint32_t g = lane[v] >> 3, l = lane[v] & 7u;
        const float* hz = r.ve.signal(g, eng::VoiceSignal::Hz);
        const float* cents = r.ve.signal(g, eng::VoiceSignal::Cents);
        ScalarGlideRef& ref = refs[v];
        for (uint32_t f = 0; f < n; ++f) {
          const bool wasLanded = ref.landed;
          const auto [eh, ec] = ref.step1(time + f);
          const float ah = hz[f * 8 + l], ac = cents[f * 8 + l];
          if (!ref.gliding) {  // held: the note's pitch (after a glide: its target) bit for bit
            ends += wasLanded;
            if (std::bit_cast<uint32_t>(ah) != std::bit_cast<uint32_t>(eh) ||
                std::bit_cast<uint32_t>(ac) != std::bit_cast<uint32_t>(ec))
              ++badEnds;
            continue;
          }
          ++points;
          const int64_t d = static_cast<int64_t>(std::bit_cast<uint32_t>(ah)) - static_cast<int64_t>(std::bit_cast<uint32_t>(eh));
          const uint32_t ulp = static_cast<uint32_t>(d < 0 ? -d : d);
          differing += ulp != 0;
          tooFar += ulp > 1;
          maxUlp = std::max(maxUlp, ulp);
          maxCents = std::max(maxCents, std::fabs(1200.0 * std::log2(static_cast<double>(ah) / static_cast<double>(eh))));
          centsOff += std::bit_cast<uint32_t>(ac) != std::bit_cast<uint32_t>(ec);
        }
      }
    });
    CHECK(r.rtViolations == 0);
    CHECK(points >= 10'000'000u);
    CHECK(ends > 1000);
    CHECK(tooFar == 0);
    CHECK(maxUlp <= 1);
    if (s == eng::RampShape::Linear) CHECK(differing == 0);
    CHECK(centsOff == 0);
    CHECK(badEnds == 0);
    MESSAGE("shape " << static_cast<int>(s) << ": " << points << " glide points, " << differing
                     << " differ from the scalar walk by 1 float ulp (max " << maxUlp << " ulp, " << maxCents
                     << " cents); " << ends << " glide ends exact");
  }
}

// The rows walk (a group without ops in the block) and the per-lane walk (a block with ops) give a frame the same
// bits: one group with every shape at once, lanes that hold, glides ending at different frames and replaced
// mid-way, gain ramps beside them, a steal-free release — at block sizes 1 / 32 / 37 / 64 / 512.
TEST_CASE("voices (OP.9): mixed shapes, held lanes and gain ramps in one group — the same bits at every block size") {
  std::vector<Ev> evs;
  for (uint32_t v = 0; v < 7; ++v) evs.push_back(on(3 + v, v + 1, 110.0f * (v + 1)));
  const eng::RampShape sh[] = {eng::RampShape::Linear, eng::RampShape::Exponential, eng::RampShape::SCurve,
                               eng::RampShape::Overshoot};
  for (uint32_t v = 0; v < 6; ++v)  // voice 7 holds
    evs.push_back(shaped(40 + 13 * v, v + 1, 97.0f * (7 - v), 150 + 211 * v, sh[v % 4], static_cast<int8_t>(90 - 40 * static_cast<int>(v))));
  evs.push_back({70, eng::noteGain(0, 2, 0.25f, 400)});
  evs.push_back({90, eng::noteGain(0, 7, 0.6f, 1000)});
  evs.push_back(shaped(500, 3, 880.0f, 300, eng::RampShape::Overshoot, 30));  // replaces voice 3's S-curve mid-way
  evs.push_back(shaped(650, 1, 55.0f, 64, eng::RampShape::Exponential, -80));
  evs.push_back({900, eng::noteGain(0, 2, 1.0f, 129)});
  evs.push_back(shaped(1300, 6, 440.0f, 1, eng::RampShape::SCurve, 0));
  std::stable_sort(evs.begin(), evs.end(), [](const Ev& a, const Ev& b) { return a.t < b.t; });
  std::vector<float> ref;
  for (const uint32_t block : {64u, 1u, 32u, 37u, 512u}) {
    CAPTURE(block);
    VoiceConfig cfg;
    Rig r(kProbe, cfg, 1, 512);
    std::vector<float> got;
    r.run(1700, block, evs, [&](int64_t, uint32_t n) {
      for (const float* p : {r.ve.signal(0, eng::VoiceSignal::Hz), r.ve.signal(0, eng::VoiceSignal::Cents), r.ve.gain(0)})
        got.insert(got.end(), p, p + static_cast<size_t>(n) * 8);
    });
    CHECK(r.rtViolations == 0);
    // Per frame: hz row, cents row, gain row.
    std::vector<float> perFrame;
    perFrame.reserve(got.size());
    size_t at = 0;
    for (uint32_t done = 0; done < 1700;) {
      const uint32_t n = std::min(block, 1700 - done);
      for (uint32_t f = 0; f < n; ++f)
        for (uint32_t k = 0; k < 3; ++k)
          perFrame.insert(perFrame.end(), got.begin() + at + (k * n + f) * 8, got.begin() + at + (k * n + f) * 8 + 8);
      at += static_cast<size_t>(n) * 24;
      done += n;
    }
    if (ref.empty()) {
      ref = perFrame;
      // The glides and gain ramps are there: voice 1's lane moves, voice 7's holds its pitch, voice 2's gain ramps.
      const uint32_t l1 = r.ve.laneOf(1) & 7u, l7 = r.ve.laneOf(7) & 7u, l2 = r.ve.laneOf(2) & 7u;
      CHECK(ref[100 * 24 + l1] != ref[101 * 24 + l1]);
      CHECK(ref[100 * 24 + l7] == 770.0f);
      CHECK(ref[1600 * 24 + l7] == 770.0f);
      CHECK(ref[1600 * 24 + l1] == 55.0f);
      CHECK(ref[200 * 24 + 16 + l2] < ref[100 * 24 + 16 + l2]);
      CHECK(ref[1600 * 24 + 16 + l2] == 1.0f);
    } else {
      size_t bad = 0;
      // From frame 10: before its onset a lane reads hz 0 inside its first block and the free lane's values before it.
      for (size_t i = 10 * 24; i < ref.size(); ++i) bad += std::bit_cast<uint32_t>(ref[i]) != std::bit_cast<uint32_t>(perFrame[i]);
      CHECK(bad == 0);
    }
  }
}

// VP.10b: voice.pressure / voice.timbre: param rate, the value at the END of each block (steps, ramps in closed form),
// 0 / 0.5 at a note-on and on a free lane; per note; a deferred note keeps its own; moved voices keep theirs; the
// patch reads them smoothed (its param ramps): no step in the output. RtScope over every block.
TEST_CASE("voices (VP.10b): Pressure / Timbre events → voice.pressure / voice.timbre per lane (end of block, ramps)") {
  const char* kExpr = R"(
patch Expr {
  out y : audio voice
  y = gate_to_real(voice.gate) * voice.pressure
}
)";
  VoiceConfig cfg;
  Rig r(kExpr, cfg, 2, 64);
  auto ex = [](int64_t t, eng::NoteEventKind k, uint32_t id, float v, uint32_t ramp = 0) {
    return Ev{t, eng::noteExpression(k, 0, id, v, ramp)};
  };
  using K = eng::NoteEventKind;
  const float* p = r.ve.signal(0, eng::VoiceSignal::Pressure);
  const float* tb = r.ve.signal(0, eng::VoiceSignal::Timbre);
  // Block 0: note 1 (lane 0) with pressure 0.5 at frame 10, note 2 (lane 1) only a timbre step.
  auto y = r.run(64, 64, {on(0, 1, 110.0f), ex(10, K::Pressure, 1, 0.5f), on(5, 2, 220.0f), ex(20, K::Timbre, 2, 0.9f)});
  CHECK(p[0] == 0.5f);
  CHECK(tb[0] == eng::kDefaultTimbre);
  CHECK(p[1] == 0.0f);
  CHECK(tb[1] == 0.9f);
  CHECK(p[2] == 0.0f);  // free lanes
  CHECK(tb[2] == eng::kDefaultTimbre);
  // A ramp to 1 over 128 frames from frame 0 of block 1: 0.75 at its end, 1 a block later, then held.
  y = r.run(64, 64, {ex(64, K::Pressure, 1, 1.0f, 128), ex(64, K::Pressure, 2, 2.0f)});  // (2: clamped to 1)
  CHECK(p[0] == doctest::Approx(0.75f));
  CHECK(p[1] == 1.0f);
  y = r.run(64, 64);
  CHECK(p[0] == 1.0f);
  // A ramp that a later event replaces starts the new one where it is.
  y = r.run(64, 64, {ex(192, K::Pressure, 1, 0.0f, 64), ex(224, K::Pressure, 1, 0.5f, 32)});
  CHECK(p[0] == doctest::Approx(0.5f));  // 0.5 reached at 256 = this block's end
  // Released and ended: a freed lane reads the defaults again.
  y = r.run(64 * 40, 64, {off(256, 1), off(256, 2)});
  CHECK(r.ve.laneStatus(0) == eng::LaneStatus::Free);
  CHECK(p[0] == 0.0f);
  CHECK(tb[1] == eng::kDefaultTimbre);
  CHECK(r.ve.stats().expressionEvents == 6);
  CHECK(r.rtViolations == 0);
  // The patch's param ramp smooths a step: the output never jumps by the step's size.
  const int64_t t0 = r.time;
  y = r.run(64 * 30, 64, {on(t0, 3, 110.0f), ex(t0 + 640, K::Pressure, 3, 1.0f)});
  const std::vector<float>& out = y[r.mixIndex("y")];
  float jump = 0.0f;
  for (size_t i = 650; i < out.size(); ++i) jump = std::max(jump, std::fabs(out[i] - out[i - 1]));
  CHECK(out.back() == doctest::Approx(1.0f));
  CHECK(jump < 0.01f);  // a 20 ms ramp: ~1 / 960 per sample
}

TEST_CASE("OPT E2 voices: ops of many lanes, interleaved, several of a lane in one frame and block, are played in their order") {
  // The buckets hold indices into the block's ops: `f` is the sum of the sounding lanes' Hz.
  constexpr uint32_t kNotes = 16, kFrames = 128;
  VoiceConfig cfg;
  Rig r(kProbe, cfg, 2, kFrames);
  std::vector<Ev> evs;
  std::vector<float> want(kFrames, 0.0f);
  for (uint32_t i = 0; i < kNotes; ++i) evs.push_back(on(0, 1 + i, 100.0f));
  std::vector<float> hz(kNotes, 100.0f);
  for (uint32_t f = 0; f < kFrames; ++f) {
    for (uint32_t k = 0; f > 0 && k < 2; ++k) {  // two steps of one note in a frame: the later one holds
      const uint32_t i = (f * 7) % kNotes;       // (not lane after lane)
      hz[i] = 64.0f + static_cast<float>((f * 13 + k * 5 + i) % 400);
      evs.push_back(pitch(f, 1 + i, hz[i]));
    }
    for (const float h : hz) want[f] += h;  // (whole numbers: exact)
  }
  const auto out = r.run(kFrames, kFrames, evs);
  const std::vector<float>& f = out[r.mixIndex("f")];
  bool same = true;
  for (uint32_t i = 0; i < kFrames; ++i) same = same && f[i] == want[i];
  CHECK(same);
  CHECK(r.ve.stats().droppedEvents == 0);
  CHECK(r.rtViolations == 0);
}

TEST_CASE("OPT E2 voices: at 512 events a block (the app's), a block with more of them loses note-ons, no note-off") {
  VoiceConfig cfg;
  cfg.maxEventsPerBlock = 512;
  Rig r(kProbe, cfg, 2, 64);
  std::vector<Ev> evs;
  for (uint32_t i = 0; i < 600; ++i) evs.push_back(on(i / 20, 1 + i, 100.0f + static_cast<float>(i)));
  for (uint32_t i = 0; i < 600; ++i) evs.push_back(off(40 + i / 60, 1 + i));
  r.run(64, 64, evs);
  CHECK(r.ve.stats().droppedEvents == 88);
  CHECK(r.ve.stats().noteOffs == 600);
  for (uint32_t l = 0; l < r.ve.lanes(); ++l) CHECK(r.ve.laneStatus(l) != eng::LaneStatus::Held);
}
