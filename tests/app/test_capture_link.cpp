// T6.9: Capture MIDI through the playback link (pq/app/project_link.h "Capture MIDI", pq/app/midi_capture.h):
//   playing   notes played (MIDI port) while the transport runs land on the song samples they were played on (±1 ms),
//             a second capture takes only what came after the first, a ≥ 2-bar silence starts a new phrase; one undo
//             step each
//   stopped   a one-bar groove at 97 BPM (accented quarters, soft offbeats): the tempo becomes 97 ±1 (a project
//             without clips), a looped one-bar clip at the insert marker's bar, the notes on its half-beat grid; ONE
//             undo step restores the tempo and removes the clip; with a clip in the project the tempo stays
//   identities Keys / Hz on 31-EDO and a MOS: the route table's identities (Keys: the key's Degree; Hz: its Hz frozen
//             as Cents, a note-on bend frozen in within 0.001 cent), the computer keyboard's degrees too
//   dispatch  Ctrl+Shift+C through a ViewContext on the link and the Shell (TestDriver key events), Ctrl+Z undoes it
// Every engine block runs under RtScope (the capture-write path on the audio thread allocates nothing).
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "../document/groove_util.h"
#include "playback_fixture.h"
#include "pq/app/midi_capture.h"
#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/input_map.h"
#include "pq/document/region_groove.h"
#include "pq/ui/test_driver.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_context.h"

using namespace pq;
using namespace pq::doc;
using pq::app::LinkConfig;
using pq::app::ProjectLink;

namespace {

constexpr uint32_t kBlock = 64;
constexpr double kRate = 48000.0;

enum class World { Edo31, Mos };

TuningDef worldDef(World w) {
  TuningDef d;
  if (w == World::Edo31) {
    d.system = tuning::Edo::make(31).value();
  } else {
    tuning::MosParams m;
    m.n = 7;
    m.period = 1200.0;
    m.generator = 705.0;
    d.system = m;
  }
  return d;
}

// A MIDI track in tuning `w` with note input `mode`, armed (Monitor Auto: it listens to every port and the keyboard).
TrackId midiTrack(DocumentStore& store, World w, NoteInputMode mode) {
  IdSource& ids = store.ids();
  const TrackId track = ids.track();
  const TuningId tuning = ids.tuning();
  Batch b{"midi", {}};
  b.commands.push_back(AddTuning{TuningSlot{tuning, "t", Colour{0x2266AA}, worldDef(w)}});
  b.commands.push_back(AddTrack{playback_fixture::track(track, TrackKind::Midi, "Keys"), {}, kAppend});
  b.commands.push_back(SetTrackTuning{track, TuningAssignment::mainTuning(tuning)});
  b.commands.push_back(SetNoteInput{track, NoteInput{mode, InputKeyMap::Tuning}});
  (void)playback_fixture::instrument(b, ids, track, ids.device());
  REQUIRE(store.dispatch(b).ok());
  playback_fixture::wireSeries(store);
  auto arm = ops::armTrack(*store.current(), track, true);
  REQUIRE(arm.ok());
  REQUIRE(store.dispatch(arm->command).ok());
  return track;
}

engine::RawMidi midi(uint8_t status, uint8_t d1, uint8_t d2) {
  engine::RawMidi m;
  m.port = 0;
  m.status = status;
  m.d1 = d1;
  m.d2 = d2;
  return m;  // no stamp: it plays at the start of the block that drains it
}

struct Rig {
  DocumentStore store{playback_fixture::unwiredDefaultProject()};
  std::unique_ptr<ProjectLink> link;
  ListenerId sub = 0;
  int64_t time = 0;
  std::vector<float> l = std::vector<float>(kBlock), r = std::vector<float>(kBlock);

  ~Rig() {
    if (link) store.unsubscribe(sub);
    link.reset();
  }
  void start() {
    LinkConfig c;
    c.compileThread = false;
    c.jit = false;
    c.sleepAfterMs = 0.0f;
    auto made = ProjectLink::create(c, store.current());
    REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
    link = std::move(made.value());
    link->setRecordStore(&store);
    sub = store.subscribe([this](const StoreEvent& e) { link->onDocumentChange(e); });
    link->setLivePorts({"Port"}, {2.0f});
    link->flush();
  }
  void block() {
    float* outs[2] = {l.data(), r.data()};
    {
      RtScope rt;
      DenormalGuard dg;
      link->engine().process(engine::AudioBlock{nullptr, 0, outs, 2, kBlock, time});
    }
    time += kBlock;
  }
  void run(uint32_t blocks) {
    for (uint32_t b = 0; b < blocks; ++b) {
      block();
      if ((b & 15) == 15) (void)link->playhead();
      if ((b & 255) == 255) link->collect();
    }
    (void)link->playhead();
  }
  // Runs blocks until engine time `t` (the next block starts at or after it).
  void runTo(int64_t t) {
    while (time < t) block();
    (void)link->playhead();
  }
  void push(const engine::RawMidi& m) { REQUIRE(link->livePorts()->push(0, m)); }
  int64_t song() { return link->engine().timeline().songSample(); }  // between blocks: the next block's first sample
  const Track& track(TrackId id) const {
    const Track* t = findTrackPtr(*store.current(), id);
    REQUIRE(t != nullptr);
    return *t;
  }
  std::vector<Note> notesOf(const ClipSlot& c) const { return {c.clip->notes.begin(), c.clip->notes.end()}; }
  int64_t sampleAt(Ticks t) const { return store.current()->timeline->tempoMap.ticksToSamples(t, kRate); }
};

}  // namespace

TEST_CASE("T6.9 capture: playing, notes land where they were played (±1 ms); since the last capture; the last phrase") {
  Rig r;
  const TrackId t = midiTrack(r.store, World::Edo31, NoteInputMode::Keys);
  r.start();
  r.run(10);
  r.link->play(0);
  r.run(37);  // not on a bar: the clip starts on the bar before the first note
  REQUIRE(r.link->playhead().playing);
  struct Played {
    int64_t on, off;  // song samples
  };
  std::vector<Played> played;
  auto play = [&](uint8_t key, uint32_t holdBlocks, uint32_t afterBlocks) {
    r.push(midi(0x90, key, 100));
    const int64_t on = r.song();
    r.run(holdBlocks);
    r.push(midi(0x80, key, 50));
    const int64_t off = r.song();
    r.run(afterBlocks);
    played.push_back({on, off});
  };
  play(60, 100, 50);
  play(64, 37, 3);
  play(67, 200, 1);
  CHECK(r.link->captureRing(t) != nullptr);
  const size_t undo0 = r.store.history().cursor();
  REQUIRE(r.link->captureMidi(0));
  CHECK(r.store.history().cursor() == undo0 + 1);  // one undo step
  {
    const Track& tr = r.track(t);
    REQUIRE(tr.clips.size() == 1);
    const NoteClip& c = *tr.clips[0].clip;
    CHECK_FALSE(c.loop.enabled);
    CHECK(c.start == 0);  // the bar of the first note
    CHECK(c.length % kTicksPerWhole == 0);
    const std::vector<Note> notes = r.notesOf(tr.clips[0]);
    REQUIRE(notes.size() == 3);
    for (size_t i = 0; i < 3; ++i) {
      CAPTURE(i);
      const int64_t s0 = r.sampleAt(c.start + notes[i].start), s1 = r.sampleAt(c.start + notes[i].start + notes[i].length);
      CHECK(std::llabs(s0 - played[i].on) <= 48);  // ±1 ms
      CHECK(std::llabs(s1 - played[i].off) <= 48);
      CHECK(notes[i].velocity == 100.0f);
      CHECK(notes[i].releaseVelocity == doctest::Approx(50.0f).epsilon(0.02));
    }
  }
  // Since the last capture: only the new note, 1.5 bars later (the silence is shorter than 2 bars).
  r.run(static_cast<uint32_t>(1.5 * 2.0 * kRate / kBlock));
  played.clear();
  play(62, 20, 5);
  REQUIRE(r.link->captureMidi(0));
  {
    const Track& tr = r.track(t);
    REQUIRE(tr.clips.size() == 2);
    const std::vector<Note> notes = r.notesOf(tr.clips[1]);
    REQUIRE(notes.size() == 1);
    CHECK(std::llabs(r.sampleAt(tr.clips[1].clip->start + notes[0].start) - played[0].on) <= 48);
  }
  // The last phrase: two notes, a 2.5-bar silence, two notes: only the last two are captured.
  r.run(static_cast<uint32_t>(3.0 * 2.0 * kRate / kBlock));
  play(70, 10, 10);
  play(71, 10, 0);
  r.run(static_cast<uint32_t>(2.5 * 2.0 * kRate / kBlock));
  played.clear();
  play(72, 10, 10);
  play(73, 10, 0);
  REQUIRE(r.link->captureMidi(0));
  {
    const Track& tr = r.track(t);
    REQUIRE(tr.clips.size() == 3);
    const std::vector<Note> notes = r.notesOf(tr.clips[2]);
    REQUIRE(notes.size() == 2);
    CHECK(std::llabs(r.sampleAt(tr.clips[2].clip->start + notes[0].start) - played[0].on) <= 48);
    CHECK(std::llabs(r.sampleAt(tr.clips[2].clip->start + notes[1].start) - played[1].on) <= 48);
  }
  CHECK_FALSE(r.link->captureMidi(0));  // nothing new
}

TEST_CASE("T6.9 capture: stopped at 97 BPM, the tempo becomes 97 ±1 and a one-bar loop lands at the insert marker's bar") {
  Rig r;
  const TrackId t = midiTrack(r.store, World::Edo31, NoteInputMode::Keys);
  REQUIRE_FALSE(ops::projectHasClips(*r.store.current()));
  r.start();
  r.run(10);
  const double beat = 60.0 / 97.0 * kRate;  // samples
  const int64_t t0 = r.time + 256;
  // One bar: accented quarters (velocity 120) and soft offbeat eighths (10), each a sixteenth long.
  for (int k = 0; k < 8; ++k) {
    const auto on = t0 + static_cast<int64_t>(std::llround(k * beat / 2.0));
    const auto off = on + static_cast<int64_t>(std::llround(beat / 4.0));
    r.runTo(on);
    r.push(midi(0x90, static_cast<uint8_t>(60 + k), k % 2 == 0 ? 120 : 10));
    r.runTo(off);
    r.push(midi(0x80, static_cast<uint8_t>(60 + k), 64));
  }
  r.run(100);
  REQUIRE_FALSE(r.link->playhead().playing);
  const Snapshot before = r.store.current();
  const Ticks marker = 2 * kTicksPerWhole + kPpq + 17;  // inside bar 3
  REQUIRE(r.link->captureMidi(marker));
  const Project& p = *r.store.current();
  CHECK(p.timeline->tempo.front().bpm == doctest::Approx(97.0).epsilon(1.0 / 97.0));  // ±1 BPM
  const Track& tr = r.track(t);
  REQUIRE(tr.clips.size() == 1);
  const NoteClip& c = *tr.clips[0].clip;
  CHECK(c.start == 2 * kTicksPerWhole);  // the insert marker's bar
  CHECK(c.length == kTicksPerWhole);     // one 4/4 bar
  CHECK(c.loop.enabled);
  CHECK(c.loop.start == 0);
  CHECK(c.loop.end == kTicksPerWhole);
  const std::vector<Note> notes = r.notesOf(tr.clips[0]);
  REQUIRE(notes.size() == 8);
  CHECK(notes[0].start == 0);
  for (int k = 0; k < 8; ++k) {
    CAPTURE(k);
    // On the half-beat grid within the blocks' quantisation (64 frames ≈ 1.3 ms) and the tempo's rounding.
    CHECK(std::llabs(notes[static_cast<size_t>(k)].start - k * kPpq / 2) < kPpq / 50);
  }
  // ONE undo step: the tempo back, the clip gone.
  REQUIRE(r.store.undo());
  CHECK(r.store.current()->timeline->tempo.front().bpm == before->timeline->tempo.front().bpm);
  CHECK(r.track(t).clips.empty());
  // With a clip in the project the tempo stays (the notes keep their real time at it).
  REQUIRE(r.store.redo());
  const double tempo = r.store.current()->timeline->tempo.front().bpm;
  r.run(10);
  const int64_t t1 = r.time;
  for (int k = 0; k < 4; ++k) {
    r.runTo(t1 + static_cast<int64_t>(std::llround(k * 0.5 * kRate)));  // 120 BPM quarters
    r.push(midi(0x90, 60, 100));
    r.run(20);
    r.push(midi(0x80, 60, 64));
  }
  r.run(10);
  REQUIRE(r.link->captureMidi(8 * kTicksPerWhole));
  CHECK(r.store.current()->timeline->tempo.front().bpm == tempo);
  const Track& tr2 = r.track(t);
  REQUIRE(tr2.clips.size() == 2);
  const std::vector<Note> n2 = r.notesOf(tr2.clips[1]);
  REQUIRE(n2.size() == 4);
  const double ticksPerSecond = tempo * kPpq / 60.0;
  CHECK(std::llabs(n2[1].start - static_cast<Ticks>(0.5 * ticksPerSecond)) < kPpq / 50);
}

// AQ.20 (audit app-io-6): the ticks were stored as heard, so the clip went through the track's groove a second time.
TEST_CASE("AQ.20 capture: on a grooved track the clip plays what was played, captured while playing and stopped") {
  Rig r;
  const TrackId t = midiTrack(r.store, World::Edo31, NoteInputMode::Keys);
  GrooveLayers swing;
  swing.beat = grooveSwing(grooveDivide(kPpq, 2), 1.0 / 3.0);  // the off-beat 8ths a third of an 8th late
  groove_test::trackGroove(r.store, t, {groove_test::section({0, 64 * kPpq}, swing)});
  r.start();
  r.run(10);
  auto groove = [&](const RegionWarps& w) { return w.noteWarp(t); };
  auto play = [&](uint8_t key, uint32_t holdBlocks) {
    r.push(midi(0x90, key, 100));
    const int64_t on = r.link->playhead().playing ? r.song() : r.time;
    r.run(holdBlocks);
    r.push(midi(0x80, key, 50));
    return std::pair<int64_t, int64_t>{on, r.link->playhead().playing ? r.song() : r.time};
  };
  std::vector<std::pair<int64_t, int64_t>> played;
  r.link->play(0);
  r.run(37);
  for (const uint32_t gap : {90u, 143u, 187u, 201u, 240u}) {  // on and between the swung 8ths
    played.push_back(play(60, 77));
    r.run(gap);
  }
  REQUIRE(r.link->captureMidi(0));
  {
    const RegionWarps w(*r.store.current());
    REQUIRE_FALSE(groove(w).identity());
    REQUIRE(r.track(t).clips.size() == 1);
    const NoteClip& c = *r.track(t).clips[0].clip;
    const std::vector<Note> notes = r.notesOf(r.track(t).clips[0]);
    REQUIRE(notes.size() == played.size());
    Ticks moved = 0;
    for (size_t i = 0; i < notes.size(); ++i) {
      CAPTURE(i);
      const Ticks a = c.start + notes[i].start, b = a + notes[i].length;
      CHECK(std::llabs(r.sampleAt(groove(w).fwd(a)) - played[i].first) <= 48);  // ±1 ms
      CHECK(std::llabs(r.sampleAt(groove(w).fwd(b)) - played[i].second) <= 48);
      moved = std::max(moved, std::abs(groove(w).fwd(a) - a));
    }
    CHECK(moved > kPpq / 20);  // the groove moves some of them: the case is one
  }
  // Stopped: its first note on the bar of the insert marker, the others where they were played after it.
  r.link->stop();
  r.run(200);
  played.clear();
  for (const uint32_t gap : {90u, 143u, 187u, 60u}) {
    played.push_back(play(64, 40));
    r.run(gap);
  }
  REQUIRE(r.link->captureMidi(8 * kPpq));
  {
    const RegionWarps w(*r.store.current());
    REQUIRE(r.track(t).clips.size() == 2);
    const NoteClip& c = *r.track(t).clips[1].clip;
    CHECK(c.start == 8 * kPpq);
    const std::vector<Note> notes = r.notesOf(r.track(t).clips[1]);
    REQUIRE(notes.size() == played.size());
    for (size_t i = 0; i < notes.size(); ++i) {
      CAPTURE(i);
      const int64_t at = r.sampleAt(groove(w).fwd(c.start + notes[i].start)) - r.sampleAt(c.start);
      CHECK(std::llabs(at - (played[i].first - played[0].first)) <= 48);
    }
  }
}

TEST_CASE("T6.9 capture: Keys and Hz identities on 31-EDO and a MOS (Hz within 0.001 cent), the computer keyboard too") {
  for (const World w : {World::Edo31, World::Mos})
    for (const NoteInputMode mode : {NoteInputMode::Keys, NoteInputMode::Hz}) {
      CAPTURE(static_cast<int>(w));
      CAPTURE(static_cast<int>(mode));
      Rig r;
      const TrackId t = midiTrack(r.store, w, mode);
      r.start();
      r.run(10);
      const uint8_t k1 = 78, k2 = 55;
      r.push(midi(0xE0, 0, 0x50));  // bend +50 cents (of a 2-semitone range)
      r.run(2);
      r.push(midi(0x90, k1, 100));
      r.run(50);
      r.push(midi(0x80, k1, 40));
      r.push(midi(0xE0, 0, 0x40));  // centre
      r.run(10);
      r.push(midi(0x90, k2, 90));
      r.run(30);
      r.link->liveKey(1, 3, 100.0f, true);  // the computer keyboard: equave +1, step 3
      r.run(30);
      r.link->liveKey(1, 3, 0.0f, false);
      r.run(10);  // k2 still held: it ends at the capture
      REQUIRE(r.link->captureMidi(0));
      const Track& tr = r.track(t);
      REQUIRE(tr.clips.size() == 1);
      std::vector<Note> notes = r.notesOf(tr.clips[0]);
      REQUIRE(notes.size() == 3);
      std::sort(notes.begin(), notes.end(), [](const Note& a, const Note& b) { return a.start < b.start; });
      auto map = buildInputPitchMap(*r.store.current(), t);
      REQUIRE(map.ok());
      const InputPitch& p1 = (*map)->at(k1);
      const InputPitch& p2 = (*map)->at(k2);
      const InputPitch pk = (*map)->pitchForDegree(1 * (*map)->degreesPerEquave() + 3);
      REQUIRE(p1.mapped);
      REQUIRE(p2.mapped);
      REQUIRE(pk.mapped);
      CHECK(notes[1].pitch == p2.id);
      CHECK(notes[2].pitch == pk.id);
      if (mode == NoteInputMode::Keys) {
        CHECK(notes[0].pitch.kind() == tuning::PitchKind::Degree);
        CHECK(notes[0].pitch == p1.id);  // the bend moved the voice; the identity is the key's degree
        CHECK(notes[2].pitch.kind() == tuning::PitchKind::Degree);
      } else {
        REQUIRE(notes[0].pitch.kind() == tuning::PitchKind::Cents);
        const TuningDef def = worldDef(w);
        const double want = 1200.0 * std::log2(p1.hz * std::exp2(50.0 / 1200.0) / def.referenceHz);
        CHECK(std::fabs(notes[0].pitch.cents() - want) < 0.001);  // the note-on bend frozen in, not a 128-key grid
        CHECK(std::fabs(notes[1].pitch.cents() - 1200.0 * std::log2(p2.hz / def.referenceHz)) < 0.001);
        CHECK(notes[2].pitch.kind() == tuning::PitchKind::Cents);
      }
    }
}

TEST_CASE("T6.9 capture: Ctrl+Shift+C through the window's key dispatch captures; Ctrl+Z undoes it in one step") {
  DocumentStore st{playback_fixture::unwiredDefaultProject()};
  const TrackId t = midiTrack(st, World::Edo31, NoteInputMode::Keys);
  LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  c.jit = false;
  auto l = ProjectLink::create(c, st.current());
  REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
  std::unique_ptr<ProjectLink> link = std::move(*l);
  auto ctx = std::make_unique<views::ViewContext>(*link);
  ctx->store().reset(st.current());
  link->attach(*ctx);
  ctx->setDeviceLibrary(&link->devices());
  ui::TestDriver d{1280, 800};
  auto s = views::Shell::create(d.tree(), *ctx);
  REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
  std::unique_ptr<views::Shell> shell = std::move(*s);
  d.tree().layoutNow();
  d.step();
  link->setLivePorts({"Port"}, {2.0f});
  link->flush();
  int64_t time = 0;
  float lb[kBlock], rb[kBlock];
  float* outs[2] = {lb, rb};
  auto run = [&](uint32_t blocks) {
    for (uint32_t b = 0; b < blocks; ++b) {
      RtScope rt;
      link->engine().process(engine::AudioBlock{nullptr, 0, outs, 2, kBlock, time});
      time += kBlock;
    }
  };
  run(10);
  for (int k = 0; k < 3; ++k) {
    REQUIRE(link->livePorts()->push(0, midi(0x90, static_cast<uint8_t>(60 + k), 100)));
    run(40);
    REQUIRE(link->livePorts()->push(0, midi(0x80, static_cast<uint8_t>(60 + k), 64)));
    run(20);
  }
  auto clipsOf = [&] { return findTrackPtr(*ctx->doc(), t)->clips.size(); };
  REQUIRE(clipsOf() == 0);
  d.press("Ctrl+Shift+C");
  d.step();
  REQUIRE(clipsOf() == 1);
  CHECK(findTrackPtr(*ctx->doc(), t)->clips[0].clip->notes.size() == 3);
  CHECK(ctx->store().history().cursor() >= 1);
  d.press("Ctrl+Z");
  d.step();
  CHECK(clipsOf() == 0);
  // Nothing new: the status line says so, no undo step.
  const size_t undo = ctx->store().history().cursor();
  d.press("Ctrl+Shift+C");
  d.step();
  CHECK(ctx->store().history().cursor() == undo);
  d.tree().setRoot(std::make_unique<ui::Widget>());
  shell.reset();
  link->detach();
  ctx.reset();
  link.reset();
}

// M6 review M4 / M5 (probe_input_ids §2, §3): Capture stores what was played — the tuning or the track's note input
// mode changed between playing and Capture must not change a captured identity.
TEST_CASE("M6 review M4 / M5: captured notes keep their played identity across a tuning change and a mode switch") {
  for (const NoteInputMode mode : {NoteInputMode::Hz, NoteInputMode::Keys}) {
    CAPTURE(static_cast<int>(mode));
    Rig r;
    const TrackId t = midiTrack(r.store, World::Edo31, mode);
    r.start();
    r.run(10);
    auto before = buildInputPitchMap(*r.store.current(), t);
    REQUIRE(before.ok());
    const uint8_t k1 = 78;
    const InputPitch played = (*before)->at(k1);
    REQUIRE(played.mapped);
    r.push(midi(0xE0, 0, 0x50));  // +50 cents
    r.run(2);
    r.push(midi(0x90, k1, 100));
    r.run(50);
    r.push(midi(0x80, k1, 40));
    r.push(midi(0xE0, 0, 0x40));
    r.run(10);
    // Between playing and Capture: 12-EDO instead of 31-EDO (M4), and the other note world (M5).
    TuningId tid;
    for (const auto& s : *r.store.current()->tunings)
      if (s->name == "t") tid = s->id;
    REQUIRE(r.store.dispatch(SetTuningDef{tid, TuningDef{}}).ok());
    REQUIRE(r.store.dispatch(SetNoteInput{t, NoteInput{mode == NoteInputMode::Hz ? NoteInputMode::Keys : NoteInputMode::Hz,
                                                       InputKeyMap::Tuning}}).ok());
    r.run(10);
    REQUIRE(r.link->captureMidi(0));
    const Track& tr = r.track(t);
    REQUIRE(tr.clips.size() == 1);
    const std::vector<Note> notes = r.notesOf(tr.clips[0]);
    REQUIRE(notes.size() == 1);
    if (mode == NoteInputMode::Keys) {
      CHECK(notes[0].pitch == played.id);  // still the key's degree (was a bent Cents after the switch)
    } else {
      REQUIRE(notes[0].pitch.kind() == tuning::PitchKind::Cents);
      CHECK(notes[0].pitch.cents() == played.id.cents() + 50.0);  // was −551.6 cents off after the tuning change
    }
  }
}

TEST_CASE("VP.10b capture: Capture MIDI keeps an MPE note's bend, pressure and timbre as its curves (playing and stopped)") {
  for (const bool playing : {true, false}) {
    CAPTURE(playing);
    Rig r;
    const TrackId t = midiTrack(r.store, World::Edo31, NoteInputMode::Keys);
    r.start();
    r.link->setLivePorts({"Port"}, {2.0f}, {engine::LiveMpe::On});  // the lower zone (members bend 48 semitones)
    r.link->flush();
    r.run(10);
    if (playing) {
      r.link->play(0);
      r.run(20);
    }
    r.push(midi(0xD1, 40, 0));    // member channel 2: pressure and CC 74 before the note-on (its start values)
    r.push(midi(0xB1, 74, 90));
    r.push(midi(0x91, 69, 100));
    r.run(5);
    const uint8_t sweep[] = {50, 60, 75, 90, 110, 127, 120, 100, 80};
    for (const uint8_t v : sweep) {  // one pressure step every 10 blocks (13 ms)
      r.push(midi(0xD1, v, 0));
      r.run(10);
    }
    r.push(midi(0xB1, 74, 30));
    r.push(midi(0xE1, 0, 0x48));  // a bend: +1024 / 8192 of 48 semitones = +600 cents
    r.run(40);
    r.push(midi(0x81, 69, 64));
    r.run(10);
    REQUIRE(r.link->captureMidi(0));
    const Track& tr = r.track(t);
    REQUIRE(tr.clips.size() == 1);
    const NoteClip& c = *tr.clips[0].clip;
    const std::vector<Note> notes = r.notesOf(tr.clips[0]);
    REQUIRE(notes.size() == 1);
    const NoteCurves* nc = findNoteCurves(c, notes[0].id);
    REQUIRE(nc != nullptr);
    REQUIRE_FALSE(nc->pressure.empty());
    CHECK(nc->pressure.front().tick == 0);
    CHECK(nc->pressure.front().value == doctest::Approx(40.0f / 127.0f));
    CHECK(nc->pressure.back().value == doctest::Approx(80.0f / 127.0f));
    float top = 0.0f;
    for (const Breakpoint& b : nc->pressure) top = std::max(top, b.value);
    CHECK(top == doctest::Approx(1.0f));  // the sweep's peak is kept (within half a step: it is a point here)
    REQUIRE_FALSE(nc->timbre.empty());
    CHECK(nc->timbre.front().value == doctest::Approx(90.0f / 127.0f));
    CHECK(nc->timbre.back().value == doctest::Approx(30.0f / 127.0f));
    REQUIRE_FALSE(nc->pitch.empty());
    CHECK(nc->pitch.back().value == doctest::Approx(600.0f).epsilon(1e-4));
    // The steps lie inside the note.
    Ticks lastStep = 0;
    for (size_t i = 1; i < nc->pressure.size(); ++i)
      if (nc->pressure[i].value != nc->pressure[i - 1].value) lastStep = nc->pressure[i].tick;
    CHECK(lastStep > 0);
    CHECK(lastStep < notes[0].length);
  }
}

TEST_CASE("VP.13b capture (VP review L17): notes older than the ring's kept movements are counted for the status line") {
  DocumentStore store;
  std::vector<engine::CapturedNote> notes(3);
  for (size_t i = 0; i < notes.size(); ++i) {
    notes[i].seq = i;
    notes[i].engineTime = int64_t(i) * 4800;
    notes[i].endTime = notes[i].engineTime + 2400;
    notes[i].velocity = 100.0f;
    notes[i].id = tuning::PitchId::fromDegree(int32_t(i));
  }
  app::CaptureTiming t;
  t.sampleRate = kRate;
  t.now = 48000;
  const TrackId track{1};  // (planCapture only carries it)
  for (const uint64_t lost : {uint64_t{0}, uint64_t{2}}) {
    CAPTURE(lost);
    const app::CaptureTrack ct{track, notes, {}, lost};
    const app::CapturePlan plan = app::planCapture(*store.current(), std::span<const app::CaptureTrack>(&ct, 1), t);
    REQUIRE(plan.clips.size() == 1);
    CHECK(plan.curvesLost == lost);  // seq 0 and 1 lie below it
  }
}

// BR.AN (ticket 2026-12-16_17-05-46): improvising over a looping clip for several passes, then Capture: one clip as long
// as what was played, the passes one after another (they were stacked onto the loop), the looping clip's notes copied
// into it per pass (the chords under the improvisation), a note still held cut at the capture point; the take goes
// after the track's last clip, and the status line says so (TransportPort::captureNote).
TEST_CASE("BR.AN capture over a loop: two passes give one two-loop clip, both passes in order, the playing clip's notes "
          "per pass, after the track's clips") {
  Rig r;
  const TrackId t = midiTrack(r.store, World::Edo31, NoteInputMode::Keys);
  // The chord clip under the loop: one bar (the loop), a note at its start, half a bar long.
  {
    IdSource& ids = r.store.ids();
    REQUIRE(r.store.dispatch(AddClip{t, playback_fixture::clip(ids, 0, kTicksPerWhole,
                                                               {playback_fixture::note(ids, 0, kTicksPerWhole / 2, 5)}, "Chords")})
                .ok());
  }
  r.start();
  r.link->setLoop(views::TransportLoop{0, kTicksPerWhole, true});
  r.run(10);
  r.link->play(0);
  r.run(4);
  REQUIRE(r.link->playhead().playing);
  const int64_t loopFrames = r.sampleAt(kTicksPerWhole);
  // Pass 0: a note a quarter in (held 0.2 s). Pass 1: a note a quarter in, still held at the capture.
  r.runTo(r.time + r.sampleAt(kTicksPerWhole / 4) - r.song());
  r.push(midi(0x90, 60, 100));
  const int64_t on0 = r.song();
  r.run(150);
  r.push(midi(0x80, 60, 64));
  r.runTo(r.time + loopFrames + r.sampleAt(kTicksPerWhole / 4) - r.song());  // the loop wrapped: pass 1, a quarter in
  r.push(midi(0x90, 64, 90));
  const int64_t on1 = r.song();
  r.run(100);
  CHECK(on1 < loopFrames);  // the song sample folded back into the loop
  const size_t undo0 = r.store.history().cursor();
  REQUIRE(r.link->captureMidi(0));
  CHECK(r.store.history().cursor() == undo0 + 1);
  CHECK(r.link->captureNote().find("2 loop passes as one 2-bar clip at bar 2") != std::string::npos);
  const Track& tr = r.track(t);
  REQUIRE(tr.clips.size() == 2);
  const ClipSlot& take = tr.clips[1];
  CHECK(take.clip->start == kTicksPerWhole);  // after the chord clip (it ends at bar 2)
  CHECK(take.clip->length == 2 * kTicksPerWhole);
  CHECK_FALSE(take.clip->loop.enabled);
  const std::vector<Note> notes = r.notesOf(take);
  REQUIRE(notes.size() == 4);  // the two played notes, the chord note in each pass
  // In time order: the chord (pass 0), the first played note, the chord (pass 1), the second played note.
  CHECK(notes[0].start == 0);
  CHECK(notes[0].length == kTicksPerWhole / 2);
  CHECK(notes[2].start == kTicksPerWhole);
  CHECK(notes[2].length == kTicksPerWhole / 2);
  const TempoMap& tm = r.store.current()->timeline->tempoMap;
  auto sampleOf = [&](Ticks tick) { return tm.ticksToSamples(tick, kRate); };
  CHECK(std::llabs(sampleOf(notes[1].start) - on0) <= 48);                  // pass 0, where it was played
  CHECK(std::llabs(sampleOf(notes[3].start) - (on1 + loopFrames)) <= 48);  // pass 1, one loop later
  CHECK(notes[3].start + notes[3].length <= 2 * kTicksPerWhole);           // held: cut at the capture point
}
