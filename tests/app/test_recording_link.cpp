// T6.7: recording through the playback link (pq/app/project_link.h "Recording"): an armed audio track's input is
// monitored (Auto, stopped) and recorded to a WAV bit for bit, its take placed so every input frame plays on the song
// sample it was played against (record latency 0 / 256 / 1000 frames, with and without a PDC total of 480, checked on
// the clip and in a render); 4 loop passes → 4 take lanes (contiguous regions of one file, each the whole loop, with
// and without the punch = the loop: M6 review M6) + the last in the main lane; punch records exactly [in, out) and ends
// by itself; notes in both note worlds (Keys: the map's Degree; Hz: the frozen Cents, a note-on bend within 0.001 cent)
// on 31-EDO and a MOS, kept as played across a mode / tuning change before Stop (M4 / M5); overdub merges, no overdub
// makes takes; one undo step per session; RtScope over the recording blocks. Two same-named tracks on one input write
// two files (L11). Untitled projects' recordings (C1 / H1): a folder per untitled document, a take saved while
// recording, record / undo / Save As / redo, Save As into the unsaved folder refused, an opened project inside it.
#include <doctest/doctest.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <ctime>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "playback_fixture.h"
#include "../document/groove_util.h"
#include "../support/fake_bin.h"
#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/file_io.h"
#include "pq/core/rt_scope.h"
#include "pq/document/input_map.h"
#include "pq/app/recording.h"
#include "pq/media/wav_file.h"
#include "pq/views/view_context.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/edit_clips.h"
#include "pq/document/serialize.h"  // kProjectFileName

#include <windows.h>  // GetCurrentProcessId (L13)
#include <sddl.h>  // a folder nothing can be put into (app-1)

using namespace pq;
using namespace pq::doc;
using pq::app::LinkConfig;
using pq::app::ProjectLink;
namespace fs = std::filesystem;

namespace {

constexpr uint32_t kBlock = 64;
constexpr double kRate = 48000.0;

// Input channel c at engine frame n: distinct values, exact in float (the WAV is compared bit for bit).
float source(uint32_t c, int64_t n) {
  return (c == 0 ? 1.0f : -0.5f) * static_cast<float>((n % (1 << 20)) + 1) * (1.0f / static_cast<float>(1 << 20));
}

struct Rig {
  DocumentStore store{playback_fixture::unwiredDefaultProject()};
  std::unique_ptr<ProjectLink> link;
  ListenerId sub = 0;
  fs::path dir;
  int64_t time = 0;
  std::vector<float> l = std::vector<float>(kBlock), r = std::vector<float>(kBlock);
  bool silentInput = false;

  Rig() {
    std::random_device rd;
    dir = fs::temp_directory_path() / ("pq_t67_" + std::to_string(rd()));
    bin->dir = dir / "bin";
  }
  test_support::FakeBin bin{fs::path()};
  ~Rig() {
    if (link) store.unsubscribe(sub);
    link.reset();
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  void start() {
    LinkConfig c;
    c.compileThread = false;
    c.jit = false;
    c.sleepAfterMs = 0.0f;
    c.unsavedDir = (dir / "recorded").string();
    c.recycle = bin;
    auto made = ProjectLink::create(c, store.current());
    REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
    link = std::move(made.value());
    link->setRecordStore(&store);
    sub = store.subscribe([this](const StoreEvent& e) { link->onDocumentChange(e); });
  }
  void dispatch(const Command& c) { REQUIRE(store.dispatch(c).ok()); }
  void apply(const Result<ops::Edit>& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
  }
  TrackId audioTrack(AudioInput in) {
    auto t = ops::createTrack(*store.current(), store.ids(), TrackKind::Audio);
    REQUIRE(t.ok());
    dispatch(t->command);
    const TrackId id = t->tracks.at(0);
    if (!in.none()) dispatch(SetTrackAudioInput{id, in});
    playback_fixture::wireSeries(store);  // its source into its mixer (the fixture project is unwired)
    return id;
  }
  void arm(TrackId t) { apply(ops::armTrack(*store.current(), t, true)); }
  // One engine block with the input (source() at engine time, or silence), under RtScope.
  void block() {
    std::vector<float> in0(kBlock), in1(kBlock);
    for (uint32_t f = 0; f < kBlock; ++f) {
      in0[f] = silentInput ? 0.0f : source(0, time + f);
      in1[f] = silentInput ? 0.0f : source(1, time + f);
    }
    const float* ins[2] = {in0.data(), in1.data()};
    float* outs[2] = {l.data(), r.data()};
    {
      RtScope rt;
      DenormalGuard dg;
      link->engine().process(engine::AudioBlock{ins, 2, outs, 2, kBlock, time});
    }
    time += kBlock;
  }
  void run(uint32_t blocks, std::vector<float>* out = nullptr) {
    for (uint32_t b = 0; b < blocks; ++b) {
      block();
      if (out != nullptr) out->insert(out->end(), l.begin(), l.end());
      if ((b & 15) == 15) (void)link->playhead();  // the UI's poll: notes, punch-out, the end of a session
      if ((b & 63) == 63) (void)link->recording().pump();  // the rig runs far faster than real time: drain here too,
                                                           // or a loaded machine lets the 4-s rings overflow
      if ((b & 255) == 255) link->collect();
    }
    (void)link->playhead();
  }
  const Track& track(TrackId id) const {
    const Track* t = findTrackPtr(*store.current(), id);
    REQUIRE(t != nullptr);
    return *t;
  }
  const SampleRef& sampleOf(const AudioClip& c) const {
    const SampleRef* s = findSample(*store.current(), c.sample);
    REQUIRE(s != nullptr);
    return *s;
  }
  int64_t sampleAt(Ticks t) const { return store.current()->timeline->tempoMap.ticksToSamples(t, kRate); }
};

media::WavData readTake(const Rig& r, const AudioClip& c) {
  const SampleRef& s = r.sampleOf(c);
  CHECK(isAbsoluteSamplePath(s.path));  // an untitled project records into the unsaved folder
  auto w = media::readWav(fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.path.data()), s.path.size())));
  REQUIRE_MESSAGE(w.ok(), (w.ok() ? std::string() : w.error().message));
  CHECK(w.value().sampleRate == 48000);
  CHECK(static_cast<int64_t>(w.value().frames()) == s.frames);
  return std::move(w.value());
}

double rms(const std::vector<float>& x, size_t from) {
  double s = 0.0;
  for (size_t i = from; i < x.size(); ++i) s += static_cast<double>(x[i]) * x[i];
  return std::sqrt(s / static_cast<double>(std::max<size_t>(1, x.size() - from)));
}

}  // namespace

TEST_CASE("T6.7 recording: an audio input, monitored and recorded bit for bit, lands on its song samples after the "
          "record latency (0 / 256 / 1000, PDC 0 / 480)") {
  for (const uint32_t lat : {0u, 256u, 1000u}) {
    for (const bool pdc : {false, true}) {
      CAPTURE(lat);
      CAPTURE(pdc);
      Rig r;
      const TrackId t = r.audioTrack(AudioInput{0, 1});  // mono: device input 1
      if (pdc) {  // another track 10 ms early: everything else (the recorded track, the output) is 480 late
        const TrackId other = r.audioTrack(AudioInput{});
        r.dispatch(SetTrackDelay{other, -10.0f});
      }
      r.arm(t);
      r.start();
      r.link->flush();
      r.link->engine().recorder().setDeviceLatency(lat / 2, lat - lat / 2);
      // Stopped and armed, Monitor Auto: the input is heard.
      std::vector<float> mon;
      r.run(200, &mon);
      CHECK(r.link->outputLatency() == (pdc ? 480u : 0u));
      CHECK(rms(mon, mon.size() - 4800) > 0.005);  // the input ramps to ≈ 0.012 by then
      // Record 4 s from 0 (no count-in), then Stop.
      r.link->record(0);
      const int64_t e0 = r.time;  // the Record command applies at this block's first frame
      r.run(3000);
      r.link->stop();
      r.run(4);
      REQUIRE(r.link->recordCommits() == 1);
      const Track& tr = r.track(t);
      REQUIRE(tr.takes.size() == 1);
      REQUIRE(tr.clips.size() == 1);
      REQUIRE(tr.clips[0].audio != nullptr);
      const AudioClip& c = *tr.clips[0].audio;
      CHECK(c.warp == AudioWarp::Off);
      CHECK(tr.clips[0].take == tr.takes[0]->id);
      REQUIRE(tr.takes[0]->clips.size() == 1);
      CHECK(tr.takes[0]->clips[0].audio->contentStartFrame == c.contentStartFrame);
      // The file: what was played, bit for bit: frame f was played against song sample f and captured `offset` later
      // (the input at engine time e0 + offset + f); the frames captured before were played before the take began, and
      // the last `offset` played before Stop were not captured yet.
      const int64_t off = int64_t{lat} + (pdc ? 480 : 0);
      const media::WavData w = readTake(r, c);
      REQUIRE(w.numChannels() == 1);
      REQUIRE(static_cast<int64_t>(w.frames()) == 192000 - off);
      for (int64_t f = 0; f < 192000 - off; ++f)
        if (w.channels[0][f] != source(0, e0 + off + f)) FAIL("file frame " << f << " differs");
      CHECK(c.start == 0);
      CHECK(r.sampleAt(c.start) == 0);
      CHECK(c.contentStartFrame == 0.0);
      CHECK(std::llround(c.seconds * kRate) == 192000 - off);
      // A render: the track plays its take with the input muted (Monitor Off): output frame k (PDC total late) is
      // file frame k, times the track's constant gain.
      r.dispatch(SetTrackMonitor{t, MonitorMode::Off});
      r.silentInput = true;
      REQUIRE(r.link->waitForSamples());  // the new file is loaded into the pool (a load plays silence until then)
      r.run(100);
      r.link->play(0);
      std::vector<float> out;
      r.run(2000, &out);
      const size_t lag = pdc ? 480 : 0;
      const size_t ref = 50000;
      const double g = out[ref + lag] / w.channels[0][ref];
      CHECK(std::fabs(g) > 0.3);
      double worst = 0.0;
      for (size_t k = 2000; k + lag < out.size() && k < w.frames() && k < 120000; ++k)
        worst = std::max(worst, std::fabs(out[k + lag] - g * w.channels[0][k]));
      CHECK(worst < 1e-6);
      r.link->stop();
      r.run(2);
    }
  }
}

TEST_CASE("T6.7b recording: the manual record offset (Preferences, ms) moves the take by exactly its frames") {
  // Device latency 256; offsets +2.5 ms = +120 frames, -1 ms = -48 frames, 0. The file is the same in every case; only
  // the take's placement in it moves by the offset.
  for (const double ms : {0.0, 2.5, -1.0}) {
    CAPTURE(ms);
    Rig r;
    const TrackId t = r.audioTrack(AudioInput{0, 1});
    r.arm(t);
    r.start();
    r.link->flush();
    r.link->engine().recorder().setDeviceLatency(128, 128);
    r.link->setRecordOffsetMs(ms);
    r.run(10);
    r.link->record(0);
    const int64_t e0 = r.time;
    r.run(1500);
    r.link->stop();
    r.run(4);
    REQUIRE(r.link->recordCommits() == 1);
    const Track& tr = r.track(t);
    REQUIRE(tr.clips.size() == 1);
    const AudioClip& c = *tr.clips[0].audio;
    const int64_t off = 256 + std::llround(ms * 48.0);
    CHECK(r.link->engine().recorder().latencyOffset(0) == off);
    CHECK(c.start == 0);
    CHECK(c.contentStartFrame == 0.0);
    CHECK(std::llround(c.seconds * kRate) == 96000 - off);
    const media::WavData w = readTake(r, c);
    REQUIRE(static_cast<int64_t>(w.frames()) == 96000 - off);
    CHECK(w.channels[0][0] == source(0, e0 + off));  // song sample 0 plays the frame captured `off` later
  }
  // A sample-rate change keeps the offset in ms (its frames follow the rate).
  Rig r;
  r.start();
  r.link->setRecordOffsetMs(2.5);
  REQUIRE(r.link->setSampleRate(96000.0).ok());
  CHECK(r.link->engine().recorder().latencyOffset(0) == 240);
}

TEST_CASE("T6.7 recording: 4 loop passes make 4 take lanes (contiguous regions of one file), the last also in main") {
  for (const bool punch : {false, true}) {  // M6 review M6: the punch = the loop region keeps every pass whole too
  CAPTURE(punch);
  Rig r;
  const TrackId t = r.audioTrack(AudioInput{1, 1});  // device input 2
  r.arm(t);
  if (punch) r.dispatch(SetPunch{PunchRegion{0, 4 * kPpq, true}});
  r.start();
  r.link->flush();
  r.link->engine().recorder().setDeviceLatency(128, 128);
  r.link->setLoop(views::TransportLoop{0, 4 * kPpq, true});  // 1 bar = 96 000 samples at 120 BPM
  r.run(10);
  r.link->record(0);
  const int64_t e0 = r.time;
  r.run(6000);  // exactly 4 × 96 000 frames
  r.link->stop();
  r.run(4);
  REQUIRE(r.link->recordCommits() == 1);
  const Track& tr = r.track(t);
  REQUIRE(tr.takes.size() == 4);
  REQUIRE(tr.clips.size() == 1);
  const AudioClip& main = *tr.clips[0].audio;
  CHECK(tr.clips[0].take == tr.takes[3]->id);
  double cf = 0.0;
  for (size_t k = 0; k < 4; ++k) {
    CAPTURE(k);
    CHECK(tr.takes[k]->name == "Take " + std::to_string(k + 1));
    REQUIRE(tr.takes[k]->clips.size() == 1);
    const AudioClip& c = *tr.takes[k]->clips[0].audio;
    CHECK(c.sample == main.sample);  // one continuous file for the session
    CHECK(c.start == 0);             // every pass covers the loop from its start
    CHECK(c.contentStartFrame == cf);  // contiguous: each take begins where the one before ended
    const int64_t len = std::llround(c.seconds * kRate);
    // Every pass whole; the last ends `offset` early (what was played then is captured after Stop).
    CHECK(len == (k < 3 ? 96000 : 96000 - 256));
    cf += static_cast<double>(len);
  }
  CHECK(main.contentStartFrame == tr.takes[3]->clips[0].audio->contentStartFrame);
  CHECK(main.seconds == tr.takes[3]->clips[0].audio->seconds);
  CHECK(r.link->engine().recorder().droppedFrames() == 0);
  const media::WavData w = readTake(r, main);
  REQUIRE(w.frames() == 4 * 96000 - 256);
  for (int64_t f = 0; f < 4 * 96000 - 256; ++f)
    if (w.channels[0][f] != source(1, e0 + 256 + f)) FAIL("file frame " << f << " differs");
  // One undo step takes the whole session back.
  REQUIRE(r.store.undo());
  CHECK(r.track(t).takes.empty());
  CHECK(r.track(t).clips.empty());
  }
}

TEST_CASE("T6.7 recording: punch records exactly [in, out) of what was played, and ends by itself") {
  Rig r;
  const TrackId t = r.audioTrack(AudioInput{0, 2});  // stereo: inputs 1-2
  r.arm(t);
  r.dispatch(SetPunch{PunchRegion{kPpq, 3 * kPpq, true}});  // song samples [24 000, 72 000)
  r.start();
  r.link->flush();
  r.link->engine().recorder().setDeviceLatency(100, 156);
  r.run(10);
  r.link->record(0);
  const int64_t e0 = r.time;
  r.run(1700);  // to song 108 800: past the punch-out (the session ends there, playback goes on)
  CHECK(r.link->playhead().playing);
  REQUIRE(r.link->recordCommits() == 1);
  CHECK_FALSE(r.link->playhead().recording);
  const Track& tr = r.track(t);
  REQUIRE(tr.clips.size() == 1);
  const AudioClip& c = *tr.clips[0].audio;
  CHECK(c.start == kPpq);
  CHECK(r.sampleAt(c.start) == 24000);
  CHECK(c.contentStartFrame == 0.0);
  CHECK(std::llround(c.seconds * kRate) == 48000);
  const media::WavData w = readTake(r, c);
  REQUIRE(w.numChannels() == 2);
  REQUIRE(w.frames() == 48000);  // exactly the punch region
  // Frame 0 was captured at song 24 000 + 256: what was played against song 24 000.
  for (int64_t f = 0; f < 48000; ++f)
    if (w.channels[0][f] != source(0, e0 + 24256 + f) || w.channels[1][f] != source(1, e0 + 24256 + f))
      FAIL("file frame " << f << " differs");
  r.link->stop();
  r.run(2);
}

namespace {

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

// A MIDI track in tuning `w`, note input `mode`, armed (Monitor Auto: it listens to every port).
TrackId midiTrack(Rig& r, World w, NoteInputMode mode) {
  IdSource& ids = r.store.ids();
  const TrackId track = ids.track();
  const TuningId tuning = ids.tuning();
  Batch b{"midi", {}};
  b.commands.push_back(AddTuning{TuningSlot{tuning, "t", Colour{0x2266AA}, worldDef(w)}});
  b.commands.push_back(AddTrack{playback_fixture::track(track, TrackKind::Midi, "Keys"), {}, kAppend});
  b.commands.push_back(SetTrackTuning{track, TuningAssignment::mainTuning(tuning)});
  b.commands.push_back(SetNoteInput{track, NoteInput{mode, InputKeyMap::Tuning}});
  (void)playback_fixture::instrument(b, ids, track, ids.device());
  r.dispatch(b);
  playback_fixture::wireSeries(r.store);
  r.arm(track);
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

// Frequency of a steady stretch [from, to) seconds: upward zero crossings, linearly interpolated (VP.10).
double hzOf(const std::vector<float>& x, double from, double to) {
  std::vector<double> at;
  const auto i0 = static_cast<size_t>(from * kRate), i1 = std::min(x.size(), static_cast<size_t>(to * kRate));
  for (size_t i = std::max<size_t>(i0, 1); i < i1; ++i)
    if (x[i - 1] < 0.0f && x[i] >= 0.0f) at.push_back(static_cast<double>(i - 1) + x[i - 1] / (x[i - 1] - x[i]));
  REQUIRE(at.size() > 4);
  return (static_cast<double>(at.size()) - 1.0) / ((at.back() - at.front()) / kRate);
}

}  // namespace

TEST_CASE("T6.7 recording: notes in Keys and Hz on 31-EDO and a MOS store the map's identities (Hz within 0.001 cent)") {
  for (const World w : {World::Edo31, World::Mos})
    for (const NoteInputMode mode : {NoteInputMode::Keys, NoteInputMode::Hz}) {
      CAPTURE(static_cast<int>(w));
      CAPTURE(static_cast<int>(mode));
      Rig r;
      const TrackId t = midiTrack(r, w, mode);
      r.start();
      r.link->setLivePorts({"Port"}, {2.0f});
      r.link->flush();
      r.silentInput = true;
      r.run(10);
      engine::LivePorts& ports = *r.link->livePorts();
      r.link->record(0);
      const uint8_t k1 = 78, k2 = 55;
      for (uint32_t b = 0; b < 800; ++b) {
        if (b == 9) REQUIRE(ports.push(0, midi(0xE0, 0, 0x50)));  // bend +50 cents (of a 2-semitone range)
        if (b == 10) REQUIRE(ports.push(0, midi(0x90, k1, 100)));
        if (b == 400) REQUIRE(ports.push(0, midi(0x80, k1, 40)));
        if (b == 401) REQUIRE(ports.push(0, midi(0xE0, 0, 0x40)));  // bend back to centre
        if (b == 500) REQUIRE(ports.push(0, midi(0x90, k2, 90)));  // held until Stop: ends with the pass
        r.run(1);
      }
      r.link->stop();
      r.run(4);
      REQUIRE(r.link->recordCommits() == 1);
      const Project& p = *r.store.current();
      const Track& tr = r.track(t);
      REQUIRE(tr.takes.size() == 1);
      REQUIRE(tr.clips.size() == 1);
      const NoteClip& c = *tr.clips[0].clip;
      CHECK(c.start == 0);
      const std::vector<Note> notes(c.notes.begin(), c.notes.end());
      REQUIRE(notes.size() == 2);
      auto map = buildInputPitchMap(p, t);
      REQUIRE(map.ok());
      const TempoMap& tm = p.timeline->tempoMap;
      auto tickOf = [&](int64_t block) { return static_cast<Ticks>(std::llround(tm.samplesToTicks(block * kBlock, kRate))); };
      CHECK(notes[0].start == tickOf(10));
      CHECK(notes[0].start + notes[0].length == tickOf(400));
      CHECK(notes[0].velocity == doctest::Approx(100.0f));
      CHECK(notes[1].start == tickOf(500));
      CHECK(notes[1].start + notes[1].length == c.length);  // held at Stop: to the end of the pass
      const InputPitch& p1 = (*map)->at(k1);
      const InputPitch& p2 = (*map)->at(k2);
      REQUIRE(p1.mapped);
      REQUIRE(p2.mapped);
      if (mode == NoteInputMode::Keys) {
        CHECK(notes[0].pitch.kind() == tuning::PitchKind::Degree);
        CHECK(notes[0].pitch == p1.id);  // the bend moved the voice, the identity is the key's degree
        CHECK(notes[1].pitch == p2.id);
      } else {
        REQUIRE(notes[0].pitch.kind() == tuning::PitchKind::Cents);
        const TuningDef& def = worldDef(w);
        const double want = 1200.0 * std::log2(p1.hz * std::exp2(50.0 / 1200.0) / def.referenceHz);
        CHECK(std::fabs(notes[0].pitch.cents() - want) < 0.001);  // the note-on bend frozen in
        CHECK(std::fabs(notes[1].pitch.cents() - 1200.0 * std::log2(p2.hz / def.referenceHz)) < 0.001);
        CHECK(notes[1].pitch == p2.id);
      }
    }
}

TEST_CASE("T6.7 recording: overdub merges notes into the main lane's clip; without it every session adds a take") {
  for (const bool overdub : {true, false}) {
    CAPTURE(overdub);
    Rig r;
    const TrackId t = midiTrack(r, World::Edo31, NoteInputMode::Keys);
    RecordSettings rs;
    rs.overdub = overdub;
    r.dispatch(SetRecordSettings{rs});
    r.start();
    r.link->setLivePorts({"Port"}, {2.0f});
    r.link->flush();
    r.silentInput = true;
    engine::LivePorts& ports = *r.link->livePorts();
    for (int pass = 0; pass < 2; ++pass) {
      r.run(10);
      r.link->record(0);
      for (uint32_t b = 0; b < 600; ++b) {
        if (b == 100u + 200u * static_cast<uint32_t>(pass)) REQUIRE(ports.push(0, midi(0x90, static_cast<uint8_t>(60 + pass), 100)));
        if (b == 150u + 200u * static_cast<uint32_t>(pass)) REQUIRE(ports.push(0, midi(0x80, static_cast<uint8_t>(60 + pass), 64)));
        r.run(1);
      }
      r.link->stop();
      r.run(4);
      REQUIRE(r.link->recordCommits() == static_cast<uint64_t>(pass + 1));
    }
    const Track& tr = r.track(t);
    REQUIRE(tr.clips.size() == 1);
    const std::vector<Note> notes(tr.clips[0].clip->notes.begin(), tr.clips[0].clip->notes.end());
    if (overdub) {
      CHECK(tr.takes.empty());
      CHECK(notes.size() == 2);  // both sessions' notes in the one clip
    } else {
      CHECK(tr.takes.size() == 2);
      CHECK(notes.size() == 1);  // the second session's clip replaced the first in the main lane
      CHECK(tr.clips[0].take == tr.takes[1]->id);
    }
  }
}

// AQ.21 (audit views-timeline-2, -8, session-growth-13): each read of the overlay placed all of the take's notes again, and
// a pressure or timbre movement ended the drawn note.
TEST_CASE("AQ.21 recording: the overlay takes what is new; a held note grows through its pressure; a new reader gets it all") {
  Rig r;
  // The writer thread moves the take on, and the rig runs far faster than real time: what was played is drained before each
  // read, else a read may come before the writer woke and find nothing new.
  auto read = [&r](views::RecordingOverlay& to) {
    (void)r.link->recording().pump();
    return r.link->recordingOverlay(to);
  };
  const TrackId t = midiTrack(r, World::Edo31, NoteInputMode::Keys);
  r.start();
  r.link->setLivePorts({"Port"}, {2.0f}, {engine::LiveMpe::On});
  r.link->flush();
  r.silentInput = true;
  r.run(10);
  engine::LivePorts& ports = *r.link->livePorts();
  views::RecordingOverlay o;
  r.link->record(0);
  r.run(50);
  (void)read(o);
  CHECK(o.active);
  CHECK(o.notes.empty());
  REQUIRE(ports.push(0, midi(0x91, 60, 100)));
  r.run(50);
  REQUIRE(read(o));
  REQUIRE(o.notes.size() == 1);
  CHECK(o.kept == 0);
  CHECK(o.notes[0].trackId == t.value);
  const Ticks first = o.notes[0].length;
  REQUIRE(ports.push(0, midi(0xD1, 90, 0)));
  r.run(50);
  REQUIRE(read(o));
  REQUIRE(o.notes.size() == 1);
  CHECK(o.kept == 1);
  REQUIRE(o.grown.size() == 1);
  CHECK(o.grown[0].note == 0);
  CHECK(o.grown[0].was == first);
  CHECK(o.notes[0].length > first);
  // Let go, and a higher one struck.
  REQUIRE(ports.push(0, midi(0x81, 60, 0)));
  r.run(20);
  REQUIRE(ports.push(0, midi(0x91, 72, 100)));
  r.run(20);
  REQUIRE(read(o));
  REQUIRE(o.notes.size() == 2);
  CHECK(o.kept == 1);
  const Ticks ended = o.notes[0].length;
  CHECK(o.notes[0].start + ended <= o.notes[1].start);
  const views::RecordingOverlay::Range* range = o.range(t.value);
  REQUIRE(range != nullptr);
  CHECK(range->lo == o.notes[0].hz);
  CHECK(range->hi == o.notes[1].hz);
  CHECK(range->hi > range->lo);
  r.run(50);
  REQUIRE(read(o));
  CHECK(o.notes[0].length == ended);
  REQUIRE(o.grown.size() == 1);
  CHECK(o.grown[0].note == 1);
  // Another reader gets the whole take, and the first one again after it.
  views::RecordingOverlay other;
  REQUIRE(read(other));
  CHECK(other.kept == 0);
  REQUIRE(other.notes.size() == 2);
  for (size_t i = 0; i < 2; ++i) {
    CAPTURE(i);
    CHECK(other.notes[i].start == o.notes[i].start);
    CHECK(other.notes[i].length == o.notes[i].length);
    CHECK(other.notes[i].hz == o.notes[i].hz);
  }
  r.run(20);
  REQUIRE(read(o));
  CHECK(o.kept == 0);
  CHECK(o.notes.size() == 2);
  r.link->stop();
  r.run(4);
}

// The plan's throughput check (perf: wall-clock, disk-bound; run with -Perf): 16 armed mono inputs at 48 kHz, engine
// blocks of 64, 10 minutes of audio paced at 4× real time (the disk thread must keep up with 4× the real rate), the
// writer on the sample pool's disk thread as in the app → no dropped frame, every file whole.
TEST_CASE("T6.7 recording: 16 mono inputs for 10 minutes at 4x real time drop nothing" * doctest::test_suite("perf")) {
  Rig r;
  std::vector<TrackId> tracks;
  for (uint16_t c = 0; c < 16; ++c) tracks.push_back(r.audioTrack(AudioInput{c, 1}));
  for (TrackId t : tracks) r.arm(t);
  r.start();
  r.link->flush();
  // 16 inputs: the rig's two source channels repeated.
  std::vector<std::vector<float>> in(16, std::vector<float>(kBlock));
  const float* ins[16];
  for (uint32_t c = 0; c < 16; ++c) ins[c] = in[c].data();
  float* outs[2] = {r.l.data(), r.r.data()};
  r.link->record(0);
  const uint64_t blocks = 10ull * 60 * 48000 / kBlock;
  const auto t0 = std::chrono::steady_clock::now();
  for (uint64_t b = 0; b < blocks; ++b) {
    for (uint32_t c = 0; c < 16; ++c)
      for (uint32_t f = 0; f < kBlock; ++f) in[c][f] = source(c & 1u, r.time + f);
    r.link->engine().process(engine::AudioBlock{ins, 16, outs, 2, kBlock, r.time});
    r.time += kBlock;
    if ((b & 63) == 63) {
      (void)r.link->playhead();
      // 4× real time: block b ends at (b + 1) · 64 / 48000 / 4 s.
      const auto due = t0 + std::chrono::duration<double>(static_cast<double>(b + 1) * kBlock / 48000.0 / 4.0);
      std::this_thread::sleep_until(std::chrono::time_point_cast<std::chrono::steady_clock::duration>(due));
    }
  }
  CHECK(r.link->engine().recorder().droppedFrames() == 0);
  r.link->stop();
  r.run(4);
  REQUIRE(r.link->recordCommits() == 1);
  for (TrackId t : tracks) {
    const Track& tr = r.track(t);
    REQUIRE(tr.clips.size() == 1);
    const SampleRef& s = r.sampleOf(*tr.clips[0].audio);
    CHECK(s.frames == static_cast<int64_t>(blocks * kBlock));
  }
  MESSAGE("16 inputs x 10 min at 4x real time: " << std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count()
                                                  << " s, dropped " << r.link->engine().recorder().droppedFrames());
}

TEST_CASE("T6.7b recording: removeUnsavedFolder deletes only a folder strictly inside its root") {
  std::random_device rd;
  const fs::path base = fs::temp_directory_path() / ("pq_t67b_guard_" + std::to_string(rd()));
  const fs::path root = base / "pqdaw" / "Unsaved";
  const fs::path session = root / "123-456";
  fs::create_directories(session / "samples" / "recorded");
  { std::ofstream(session / "samples" / "recorded" / "a.wav") << "x"; }
  fs::create_directories(root / "999-1");  // another run's folder
  { std::ofstream(root / "999-1" / "b.wav") << "y"; }
  { std::ofstream(base / "keep.txt") << "z"; }
  std::string why;
  CHECK(app::removeUnsavedFolder(fs::path("relative/x"), root, &why) == 0);  // relative
  CHECK(app::removeUnsavedFolder(root, root, &why) == 0);                    // the root itself
  CHECK(app::removeUnsavedFolder(root / "123-456" / ".." / "..", root, &why) == 0);  // out of it
  CHECK(app::removeUnsavedFolder(base, root, &why) == 0);                    // above it
  CHECK(app::removeUnsavedFolder(fs::path("C:/x/y"), fs::path("C:/x"), &why) == 0);  // a root next to the drive's
  CHECK(fs::exists(session / "samples" / "recorded" / "a.wav"));
  CHECK(app::removeUnsavedFolder(session, root, &why) == 4);  // the folder, samples, recorded, a.wav
  CHECK(why.empty());
  CHECK_FALSE(fs::exists(session));
  CHECK(fs::exists(root / "999-1" / "b.wav"));
  CHECK(fs::exists(base / "keep.txt"));
  CHECK(app::removeUnsavedFolder(session, root, &why) == 0);  // gone: nothing to do
  std::error_code ec;
  fs::remove_all(base, ec);
}

TEST_CASE("M6 review L13: findStaleUnsaved lists only ended sessions' folders with takes, and deletes nothing") {
  std::random_device rd;
  const fs::path root = fs::temp_directory_path() / ("pq_l13_stale_" + std::to_string(rd())) / "Unsaved";
  auto take = [](const fs::path& f) {
    fs::create_directories(f.parent_path());
    std::ofstream(f, std::ios::binary) << "RIFFxxxx";
  };
  take(root / "111-1000" / "1" / "Audio 1.wav");                  // ended (C1 layout)
  take(root / "111-1000" / "2" / "Audio 2.WAV");
  take(root / "222-900" / "samples" / "recorded" / "old.wav");    // ended (the T6.7 layout), older
  fs::create_directories(root / "333-1100" / "1");                // ended, but no takes: not offered
  take(root / "444-1200" / "1" / "live.wav");                     // still running
  take(root / "555-1300" / "1" / "own.wav");                      // this run
  take(root / "notasession" / "x.wav");                           // not a session folder
  take(root / "666-1400x" / "x.wav");
  const auto alive = [](uint32_t pid, int64_t) { return pid == 444; };
  const std::vector<app::StaleUnsavedSession> stale = app::findStaleUnsaved(root, "555-1300", alive);
  REQUIRE(stale.size() == 2);
  CHECK(stale[0].dir.filename() == "222-900");  // oldest first
  CHECK(stale[0].started == 900);
  CHECK(stale[1].dir.filename() == "111-1000");
  CHECK(stale[1].wavs.size() == 2);
  CHECK(stale[1].bytes == 16);
  CHECK(fs::exists(root / "333-1100"));  // nothing was touched
  CHECK(fs::exists(root / "111-1000" / "1" / "Audio 1.wav"));
  // The real check: this process is alive, a session named after it is not offered.
  CHECK(app::processAlive(GetCurrentProcessId(), static_cast<int64_t>(std::time(nullptr))));
  CHECK_FALSE(app::processAlive(GetCurrentProcessId(), 1000));  // a pid reused by another process
  std::error_code ec;
  fs::remove_all(root.parent_path(), ec);
}

namespace {

fs::path u8p(const std::string& s) { return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size())); }

size_t wavsIn(const fs::path& dir) {
  size_t n = 0;
  std::error_code ec;
  for (const auto& e : fs::directory_iterator(dir, ec)) n += e.path().extension() == ".wav" ? 1 : 0;
  return n;
}

// A ViewContext on the rig's link (the app's wiring: commits go to the context's store; its untitled folders are the
// link's). The rig's own store holds the starting document.
struct Attached {
  Rig& r;
  views::ViewContext ctx;
  explicit Attached(Rig& rig) : r(rig), ctx(*rig.link) {
    ctx.store().reset(r.store.current());
    r.store.unsubscribe(r.sub);
    r.link->attach(ctx);
  }
  ~Attached() {
    r.link->detach();
    r.sub = r.store.subscribe([this](const StoreEvent& e) { r.link->onDocumentChange(e); });
  }
  const SampleRef& sampleOf(TrackId t) const {
    const Track* tr = findTrackPtr(*ctx.doc(), t);
    REQUIRE(tr != nullptr);
    REQUIRE_FALSE(tr->clips.empty());
    REQUIRE(tr->clips[0].audio != nullptr);
    const SampleRef* s = findSample(*ctx.doc(), tr->clips[0].audio->sample);
    REQUIRE(s != nullptr);
    return *s;
  }
};

}  // namespace

TEST_CASE("T6.7b recording: discarding an untitled project deletes its own folder only; each untitled document gets a fresh one") {
  Rig r;
  const TrackId t = r.audioTrack(AudioInput{0, 1});
  r.arm(t);
  r.start();
  r.link->flush();
  fs::create_directories(r.dir);
  { std::ofstream(r.dir / "neighbour.txt") << "keep"; }
  // A finished session (into the first untitled document's folder), then New on it through a ViewContext: it goes.
  r.run(10);
  r.link->record(0);
  r.run(200);
  r.link->stop();
  r.run(4);
  REQUIRE(r.link->recordCommits() == 1);
  const fs::path first = u8p(r.link->unsavedRecordDir());
  REQUIRE(wavsIn(first) == 1);
  {
    Attached a(r);
    REQUIRE(a.ctx.projectDir().empty());
    CHECK(a.ctx.unsavedRecordingDir() == r.link->unsavedRecordDir());
    a.ctx.newProject();
    CHECK_FALSE(fs::exists(first));
    CHECK(fs::exists(r.dir / "neighbour.txt"));
    // The new untitled document has a folder of its own (M6 review C1).
    const fs::path second = u8p(a.ctx.unsavedRecordingDir());
    CHECK(second != first);
    CHECK(a.ctx.unsavedRecordingDir() == r.link->unsavedRecordDir());
    fs::create_directories(second);
    { std::ofstream(second / "x.wav") << "x"; }
    // Its first save moves every file of its folder into the project (referenced or not); the empty folder goes.
    REQUIRE(a.ctx.saveProjectAs((r.dir / "Song").string()).ok());
    CHECK(fs::exists(r.dir / "Song" / "samples" / "recorded" / "x.wav"));
    CHECK_FALSE(fs::exists(second));
    // A titled project's New discards nothing; the next untitled document gets a third folder.
    a.ctx.newProject();
    const fs::path third = u8p(a.ctx.unsavedRecordingDir());
    CHECK(third != second);
    fs::create_directories(third);
    { std::ofstream(third / "y.wav") << "y"; }
    // Untitled again: quitting (nothing to save) discards its folder, and only that.
    CHECK(a.ctx.confirmQuit([] {}));
    CHECK_FALSE(fs::exists(third));
    CHECK(fs::exists(r.dir / "Song" / "samples" / "recorded" / "x.wav"));
  }
}

TEST_CASE("T6.7b recording: a session still running when its untitled project is discarded ends without a commit") {
  Rig r;
  const TrackId t = r.audioTrack(AudioInput{0, 1});
  r.arm(t);
  r.start();
  r.link->flush();
  r.run(10);
  r.link->record(0);
  r.run(300);
  REQUIRE(r.link->recording().active());
  const fs::path folder = u8p(r.link->unsavedRecordDir());
  CHECK(r.link->discardUnsavedRecordings(r.link->unsavedRecordDir()) >= 2);  // the folder and the session's WAV
  CHECK_FALSE(r.link->recording().active());
  CHECK_FALSE(fs::exists(folder));
  r.run(10);
  CHECK(r.link->recordCommits() == 0);
  CHECK(r.track(t).takes.empty());
}

TEST_CASE("T6.7b recording: a first save that could neither move nor copy a recording pins the folder; no discard deletes it") {
  Rig r;
  const TrackId t = r.audioTrack(AudioInput{0, 1});
  r.arm(t);
  r.start();
  Attached a(r);
  r.link->flush();
  r.run(10);
  r.link->record(0);
  r.run(200);
  r.link->stop();
  r.run(4);
  REQUIRE(r.link->recordCommits() == 1);
  const std::string refPath = a.sampleOf(t).path;
  const fs::path wav = u8p(refPath);
  const std::string folder = r.link->unsavedRecordDir();
  REQUIRE(fs::exists(wav));
  // A file where the save's samples/recorded folder would go: neither the move nor the copy can succeed.
  const fs::path song = r.dir / "Song";
  fs::create_directories(song / "samples");
  { std::ofstream(song / "samples" / "recorded") << "in the way"; }
  REQUIRE(a.ctx.saveProjectAs(song.string()).ok());
  CHECK(a.sampleOf(t).path == refPath);  // still the unsaved file
  CHECK(a.ctx.unsavedFolderInUse(folder, false));  // the saved project pins it
  CHECK(r.link->discardUnsavedRecordings(folder) == 0);  // the link's last line of defence too
  a.ctx.newProject();
  a.ctx.newProject();
  CHECK(a.ctx.confirmQuit([] {}));
  CHECK(fs::exists(wav));
}

namespace {

// An untitled project with one recorded take.
struct Untitled {
  Rig r;
  TrackId t;
  std::unique_ptr<Attached> a;
  std::string take;   // the take's file (absolute, in the untitled document's folder)
  std::string bytes;  // ... and what is in it
  Untitled() {
    t = r.audioTrack(AudioInput{0, 1});
    r.arm(t);
    r.start();
    a = std::make_unique<Attached>(r);
    r.link->flush();
    r.run(10);
    r.link->record(0);
    r.run(200);
    r.link->stop();
    r.run(4);
    REQUIRE(r.link->recordCommits() == 1);
    take = a->sampleOf(t).path;
    REQUIRE(isAbsoluteSamplePath(take));
    bytes = read(u8p(take));
    REQUIRE_FALSE(bytes.empty());
  }
  views::ViewContext& ctx() { return a->ctx; }
  static std::string read(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
  }
  // The take as the document finds it now.
  std::string found() { return ctx().samplePath(a->sampleOf(t).id); }
  void edit(int bars) { REQUIRE(ctx().store().dispatch(SetLoop{{0, bars * kTicksPerWhole, true}}).ok()); }
  // A save writes the plugins' states first; this one cannot.
  void breakPluginStates(bool on) {
    ctx().setPluginStateSaver([on](const std::string&) -> Result<std::vector<std::pair<DeviceId, std::string>>> {
      if (on) return Error{ErrorCode::Io, "disk full", {}};
      return std::vector<std::pair<DeviceId, std::string>>{};
    });
  }
};

// Nothing can be written over it: a folder with something in it where project.pqd goes.
void blockProjectFile(const fs::path& song) {
  fs::create_directories(song / std::string(kProjectFileName));
  std::ofstream(song / std::string(kProjectFileName) / "x") << "x";
}

// While it lives no file can be put into `dir`; those in it can be read, renamed away and deleted.
struct ShutFolder {
  fs::path dir;
  explicit ShutFolder(fs::path d) : dir(std::move(d)) { set(L"D:P(D;;0x2;;;WD)(A;OICI;FA;;;WD)"); }
  ~ShutFolder() { set(L"D:P(A;OICI;FA;;;WD)"); }
  void set(const wchar_t* sddl) const {
    PSECURITY_DESCRIPTOR sd = nullptr;
    CHECK(ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sd, nullptr));  // (no REQUIRE: the destructor comes here)
    const BOOL ok = SetFileSecurityW(dir.c_str(), DACL_SECURITY_INFORMATION, sd);
    LocalFree(sd);
    CHECK(ok);
  }
};

}  // namespace

// Audit 12-24 app-1: the first save moves the recordings into the project before it writes project.pqd. When that failed they
// stayed there under project-relative paths, in a project without a folder: missing at the next edit, in the next Save As
// (to another folder: for good) and in every autosave.
TEST_CASE("app-1: a first Save As that fails leaves the untitled project and its takes as they were; the next one has them") {
  Untitled u;
  const fs::path one = u.r.dir / "One", two = u.r.dir / "Two";
  SUBCASE("the plugins' states cannot be written") { u.breakPluginStates(true); }
  SUBCASE("project.pqd cannot be written") { blockProjectFile(one); }
  SUBCASE("the folder is a file") { std::ofstream(one) << "x"; }
  const Snapshot before = u.ctx().doc();
  REQUIRE_FALSE(u.ctx().saveProjectAs(one.string()).ok());
  CHECK(u.ctx().status().find("Could not save") == 0);
  CHECK(u.ctx().projectDir().empty());
  CHECK(u.ctx().dirty());
  CHECK(u.ctx().doc() == before);
  CHECK(u.found() == u.take);
  CHECK(Untitled::read(u8p(u.take)) == u.bytes);
  CHECK(wavsIn(one / "samples" / "recorded") == 0);
  // The takes are found again after an edit, an undo and a redo of the recording.
  u.edit(3);
  REQUIRE(u.ctx().undo());
  REQUIRE(u.ctx().undo());
  REQUIRE(u.ctx().redo());
  CHECK(u.found() == u.take);
  CHECK(u.ctx().missingSamples().empty());
  // Twice is no worse than once.
  REQUIRE_FALSE(u.ctx().saveProjectAs(one.string()).ok());
  CHECK(Untitled::read(u8p(u.take)) == u.bytes);
  u.breakPluginStates(false);
  REQUIRE(u.ctx().saveProjectAs(two.string()).ok());
  REQUIRE(u.ctx().openProject(two.string()).ok());
  const std::string stored = u.a->sampleOf(u.t).path;
  CHECK_FALSE(isAbsoluteSamplePath(stored));
  CHECK(u.ctx().missingSamples().empty());
  CHECK(Untitled::read(two / u8p(stored)) == u.bytes);
}

TEST_CASE("app-1: a take that cannot go back after a failed first save is played from where it is; no discard deletes it") {
  Untitled u;
  const fs::path one = u.r.dir / "One";
  blockProjectFile(one);
  const fs::path moved = one / "samples" / "recorded" / u8p(u.take).filename();
  {
    const ShutFolder shut(u8p(u.ctx().unsavedRecordingDir()));
    REQUIRE_FALSE(u.ctx().saveProjectAs(one.string()).ok());
  }
  CHECK_FALSE(fs::exists(u8p(u.take)));
  CHECK(Untitled::read(moved) == u.bytes);
  CHECK(u.ctx().status().find("1 recording is in its samples/recorded folder now") != std::string::npos);
  CHECK(isAbsoluteSamplePath(u.a->sampleOf(u.t).path));
  CHECK(fs::equivalent(u8p(u.found()), moved));
  u.edit(3);
  REQUIRE(u.ctx().undo());
  REQUIRE(u.ctx().undo());
  REQUIRE(u.ctx().redo());  // (the redo step names it too)
  REQUIRE(fs::equivalent(u8p(u.found()), moved));
  SUBCASE("saved elsewhere: it plays from the first folder") {
    const fs::path two = u.r.dir / "Two";
    REQUIRE(u.ctx().saveProjectAs(two.string()).ok());
    REQUIRE(u.ctx().openProject(two.string()).ok());
    CHECK(u.ctx().missingSamples().empty());
    CHECK(fs::equivalent(u8p(u.found()), moved));
  }
  SUBCASE("saved there after all: it is that project's own") {
    fs::remove_all(one / std::string(kProjectFileName));
    REQUIRE(u.ctx().saveProjectAs(one.string()).ok());
    CHECK(u.a->sampleOf(u.t).path == genericUtf8Of(fs::path("samples") / "recorded" / moved.filename()));
    CHECK(u.ctx().missingSamples().empty());
  }
  SUBCASE("discarded") { u.ctx().newProject(); }
  CHECK(Untitled::read(moved) == u.bytes);
}

TEST_CASE("app-1: a take that is in use is copied; when that save fails the document keeps its own, and the next save has it") {
  Untitled u;
  const fs::path one = u.r.dir / "One", two = u.r.dir / "Two";
  blockProjectFile(one);
  const HANDLE h = CreateFileW(u8p(u.take).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  REQUIRE(h != INVALID_HANDLE_VALUE);
  CHECK_FALSE(u.ctx().saveProjectAs(one.string()).ok());
  CHECK(u.found() == u.take);
  CHECK(Untitled::read(u8p(u.take)) == u.bytes);
  CloseHandle(h);
  REQUIRE(u.ctx().saveProjectAs(two.string()).ok());
  CHECK(Untitled::read(two / u8p(u.a->sampleOf(u.t).path)) == u.bytes);
}

TEST_CASE("app-1: Save As of a titled project: a failed one changes nothing; a take that was undone is found when it is redone") {
  Untitled u;
  const fs::path one = u.r.dir / "One", bad = u.r.dir / "Bad", two = u.r.dir / "Two";
  REQUIRE(u.ctx().saveProjectAs(one.string()).ok());
  const std::string stored = u.a->sampleOf(u.t).path;
  REQUIRE_FALSE(isAbsoluteSamplePath(stored));
  blockProjectFile(bad);
  REQUIRE_FALSE(u.ctx().saveProjectAs(bad.string()).ok());
  CHECK(u.ctx().projectDir() == one.string());
  CHECK(u.a->sampleOf(u.t).path == stored);
  CHECK_FALSE(u.ctx().dirty());
  REQUIRE(u.ctx().undo());  // the take
  REQUIRE(u.ctx().saveProjectAs(two.string()).ok());
  REQUIRE(u.ctx().redo());
  CHECK(u.ctx().missingSamples().empty());
  CHECK(Untitled::read(u8p(u.found())) == u.bytes);
  REQUIRE(u.ctx().saveProject().ok());
  REQUIRE(u.ctx().openProject(two.string()).ok());
  CHECK(u.ctx().missingSamples().empty());
}

TEST_CASE("app-6: a first save to another volume copies the takes; the originals go only once project.pqd is written") {
  Untitled u;
  const fs::path one = u.r.dir / "One", two = u.r.dir / "Two";
  const fs::path unsaved = u8p(u.ctx().unsavedRecordingDir());
  int asked = 0;
  u.ctx().setTakeRename([&](const std::string&, const std::string&) -> Status {
    ++asked;
    return Error{ErrorCode::Io, "not the same device", {}};
  });
  blockProjectFile(one);
  REQUIRE_FALSE(u.ctx().saveProjectAs(one.string()).ok());
  CHECK(asked == 1);
  CHECK(wavsIn(one / "samples" / "recorded") == 1);  // the copy was made before the save failed
  CHECK(Untitled::read(u8p(u.take)) == u.bytes);
  CHECK(u.found() == u.take);
  fs::remove_all(one);  // the drive is gone
  CHECK(u.ctx().missingSamples().empty());
  SUBCASE("the next save has them, and leaves nothing behind") {
    REQUIRE(u.ctx().saveProjectAs(two.string()).ok());
    CHECK(Untitled::read(two / u8p(u.a->sampleOf(u.t).path)) == u.bytes);
    CHECK(wavsIn(unsaved) == 0);
  }
  SUBCASE("an original that cannot be removed stays") {
    const HANDLE h = CreateFileW(u8p(u.take).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    REQUIRE(h != INVALID_HANDLE_VALUE);
    const bool saved = u.ctx().saveProjectAs(two.string()).ok();
    CloseHandle(h);
    REQUIRE(saved);
    CHECK(Untitled::read(u8p(u.take)) == u.bytes);
    CHECK(Untitled::read(two / u8p(u.a->sampleOf(u.t).path)) == u.bytes);
  }
  SUBCASE("a copy that cannot be made leaves the project with the original") {
    fs::create_directories(two);
    std::ofstream(two / "samples") << "in the way";
    REQUIRE(u.ctx().saveProjectAs(two.string()).ok());
    CHECK(Untitled::read(u8p(u.take)) == u.bytes);
    CHECK(fs::equivalent(u8p(u.found()), u8p(u.take)));
    u.ctx().newProject();
    CHECK(Untitled::read(u8p(u.take)) == u.bytes);
  }
}

TEST_CASE("app-6: a take that ends after a first save to another volume is copied into the project") {
  Untitled u;
  const fs::path song = u.r.dir / "Song";
  u.ctx().setTakeRename([](const std::string&, const std::string&) -> Status { return Error{ErrorCode::Io, "not the same device", {}}; });
  const fs::path unsaved = u8p(u.ctx().unsavedRecordingDir());
  u.r.link->record(0);
  u.r.run(200);
  REQUIRE(u.ctx().saveProjectAs(song.string()).ok());
  CHECK(wavsIn(unsaved) == 1);  // the one being recorded
  u.r.link->stop();
  u.r.run(4);
  REQUIRE(u.r.link->recordCommits() == 2);
  CHECK(u.ctx().missingSamples().empty());
  CHECK(wavsIn(song / "samples" / "recorded") == 2);
  CHECK(wavsIn(unsaved) == 0);
}

TEST_CASE("app-6: renameFile and copyToNewFile never write over a file") {
  Rig r;
  fs::create_directories(r.dir);
  const fs::path a = r.dir / "a", b = r.dir / "b", c = r.dir / "c";
  std::ofstream(a) << "one";
  std::ofstream(b) << "other";
  CHECK_FALSE(renameFile(a, b).ok());
  CHECK_FALSE(copyToNewFile(a, b).ok());
  CHECK(Untitled::read(a) == "one");
  CHECK(Untitled::read(b) == "other");
  CHECK_FALSE(copyToNewFile(r.dir / "none", c).ok());
  CHECK_FALSE(fs::exists(c));
  REQUIRE(copyToNewFile(a, c).ok());
  CHECK(Untitled::read(c) == "one");
  fs::remove(c);
  REQUIRE(renameFile(a, c).ok());
  CHECK_FALSE(fs::exists(a));
}

TEST_CASE("app-8: discarding an untitled project puts its takes into the Recycle Bin; one that refuses leaves everything") {
  Untitled u;
  const fs::path take = u8p(u.take), folder = u8p(u.ctx().unsavedRecordingDir());
  fs::create_directories(folder / "samples" / "bounced");
  std::ofstream(folder / "samples" / "bounced" / "Bounce.wav") << "b";
  fs::create_directories(folder / "cache" / "freeze");
  std::ofstream(folder / "cache" / "freeze" / "render.wav") << "c";
  CHECK(u.ctx().unsavedRecordings() == 2);  // (a cache is not one)
  SUBCASE("taken") {
    u.ctx().newProject();
    CHECK(u.r.bin->items.size() == 2);
    CHECK(u.r.bin.named(take.filename()) == 1);
    CHECK(u.r.bin.named("Bounce.wav") == 1);
    CHECK_FALSE(fs::exists(folder));
    bool found = false;
    for (const fs::path& p : u.r.bin->now) found = found || Untitled::read(p) == u.bytes;
    CHECK(found);
    CHECK(u.r.link->takeUnsavedKept().empty());
  }
  SUBCASE("refused") {
    u.r.bin->refuse = true;
    u.ctx().newProject();
    CHECK(u.r.bin->calls == 1);
    CHECK(Untitled::read(take) == u.bytes);
    CHECK(fs::exists(folder / "samples" / "bounced" / "Bounce.wav"));
    CHECK(fs::exists(folder / "cache" / "freeze" / "render.wav"));
    CHECK(u.r.link->takeUnsavedKept() == "the Recycle Bin is turned off");
    CHECK(u.r.link->takeUnsavedKept().empty());
  }
  SUBCASE("saved: nothing goes there, and nothing is asked any more") {
    REQUIRE(u.ctx().saveProjectAs((u.r.dir / "Song").string()).ok());
    CHECK(u.ctx().unsavedRecordings() == 0);
    CHECK_FALSE(u.ctx().asksToLeave());
    u.ctx().newProject();
    CHECK(u.r.bin->calls == 0);
  }
}

TEST_CASE("app-8: recycleUnsavedFolder keeps removeUnsavedFolder's guards; without a bin, or with a file left over, it deletes nothing") {
  Rig r;
  const fs::path root = r.dir / "Unsaved", session = root / "123-456";
  auto put = [](const fs::path& p) {
    fs::create_directories(p.parent_path());
    std::ofstream(p) << "x";
  };
  put(session / "1" / "a.wav");
  put(session / "autosave" / "project.pqd");
  put(session / "1" / "cache" / "c.wav");
  std::string why;
  CHECK(app::recycleUnsavedFolder(root, root, r.bin, &why) == 0);
  CHECK(app::recycleUnsavedFolder(r.dir, root, r.bin, &why) == 0);
  CHECK(app::recycleUnsavedFolder(session / ".." / "..", root, r.bin, &why) == 0);
  CHECK(app::recycleUnsavedFolder(fs::path("relative/x"), root, r.bin, &why) == 0);
  CHECK(r.bin->calls == 0);
  CHECK(app::recycleUnsavedFolder(session, root, {}, &why) == 0);
  CHECK(why == "there is no Recycle Bin");
  CHECK(app::recycleUnsavedFolder(session, root, [](const std::vector<fs::path>&) -> Status { return Ok{}; }, &why) == 0);  // it says yes and does nothing
  CHECK(why.find("is still there") != std::string::npos);
  CHECK(fs::exists(session / "1" / "a.wav"));
  CHECK(fs::exists(session / "1" / "cache" / "c.wav"));
  CHECK(app::recycleUnsavedFolder(session, root, r.bin, &why) == 4);  // the take, the autosave, two folders
  CHECK(why.empty());
  CHECK(r.bin.named("a.wav") == 1);
  CHECK(r.bin.named("autosave") == 1);  // in one piece
  CHECK(r.bin->items.size() == 2);
  CHECK_FALSE(fs::exists(session));
  CHECK(fs::exists(root));
  CHECK(app::recycleUnsavedFolder(session, root, r.bin, &why) == 0);  // gone: nothing to do
  CHECK(why.empty());
}

namespace {
struct AskDialogs final : views::FileDialogs {
  views::SaveChoice choice = views::SaveChoice::Cancel;
  int changed = 0, untitled = 0;
  size_t recordings = 0;
  void chooseProjectToOpen(PathCallback done) override { done({}); }
  void chooseProjectToSave(std::string_view, PathCallback done) override { done({}); }
  views::SaveChoice askSaveChanges(std::string_view) override { return ++changed, choice; }
  views::SaveChoice askSaveUntitled(std::string_view, size_t n) override { return ++untitled, recordings = n, choice; }
};
}  // namespace

TEST_CASE("app-8: record, undo everything, close: the question comes, and after Cancel the take is still there") {
  Untitled u;
  AskDialogs ask;
  u.ctx().setFileDialogs(&ask);
  // A document that is as it was when it was made: saved, then a new one, in which a take is recorded and undone.
  REQUIRE(u.ctx().saveProjectAs((u.r.dir / "Song").string()).ok());
  u.ctx().newProject();
  CHECK(u.ctx().untouched());
  const auto apply = [&](const Result<ops::Edit>& e) {
    REQUIRE(e.ok());
    REQUIRE(u.ctx().store().dispatch(e->command).ok());
  };
  auto made = ops::createTrack(*u.ctx().doc(), u.ctx().store().ids(), TrackKind::Audio);
  REQUIRE(made.ok());
  REQUIRE(u.ctx().store().dispatch(made->command).ok());
  const TrackId t = made->tracks.at(0);
  REQUIRE(u.ctx().store().dispatch(SetTrackAudioInput{t, AudioInput{0, 1}}).ok());
  apply(ops::armTrack(*u.ctx().doc(), t, true));
  u.r.link->flush();
  u.r.run(10);
  u.r.link->record(0);
  u.r.run(200);
  u.r.link->stop();
  u.r.run(4);
  REQUIRE(u.r.link->recordCommits() == 2);
  const fs::path folder = u8p(u.ctx().unsavedRecordingDir());
  REQUIRE(wavsIn(folder) == 1);
  while (u.ctx().store().undo()) {
  }
  REQUIRE_FALSE(u.ctx().dirty());
  CHECK_FALSE(u.ctx().untouched());
  CHECK(u.ctx().askToLeave([] {}) == views::ViewContext::Leave::Stay);
  CHECK(ask.untitled == 1);
  CHECK(ask.recordings == 1);
  CHECK(ask.changed == 0);
  bool went = false;
  u.ctx().guardUnsaved([&] { went = true; });  // New, Open, recovery in place
  CHECK_FALSE(went);
  CHECK(ask.untitled == 2);
  CHECK(wavsIn(folder) == 1);
  CHECK(u.r.bin->calls == 0);
  ask.choice = views::SaveChoice::Discard;
  CHECK(u.ctx().confirmQuit([] {}));
  CHECK(ask.untitled == 3);
  CHECK(u.r.bin->items.size() == 1);
  CHECK_FALSE(u.ctx().asksToLeave());  // gone: not asked again
  u.ctx().setFileDialogs(nullptr);
}

// A take that ends while a gesture is open (a Transform preview, a held knob) waits for its end (BR22.M). A first save
// meanwhile moved its file away: the take was then not found, and never reached the document.
TEST_CASE("app-7: a take that waits for an open gesture during the first save reaches the project") {
  Untitled u;
  const fs::path song = u.r.dir / "Song";
  u.r.link->record(0);
  u.r.run(200);
  REQUIRE(u.ctx().store().beginGesture("Hold").ok());
  u.r.link->stop();
  u.r.run(4);
  REQUIRE(u.r.link->recordCommits() == 1);  // it waits
  REQUIRE(u.ctx().saveProjectAs(song.string()).ok());
  REQUIRE(u.ctx().store().inGesture());
  SUBCASE("ended") { REQUIRE(u.ctx().store().commitGesture().ok()); }
  SUBCASE("cancelled") { REQUIRE(u.ctx().store().cancelGesture().ok()); }
  u.r.run(4);
  CHECK(u.r.link->recordCommits() == 2);
  CHECK(samplesOf(*u.ctx().doc()).size() == 2);
  CHECK(u.ctx().missingSamples().empty());
  CHECK(wavsIn(song / "samples" / "recorded") == 2);
  CHECK(u.ctx().dirty());  // the saved file does not have it yet
}

TEST_CASE("app-7: closing ends the gesture and then the recording: a take that waited is in the document before anything is asked") {
  Untitled u;
  const fs::path song = u.r.dir / "Song";
  bool titled = false;
  SUBCASE("a saved project") { titled = true; }
  SUBCASE("an untitled one") {}
  if (titled) REQUIRE(u.ctx().saveProjectAs(song.string()).ok());
  u.r.link->record(0);
  u.r.run(200);
  REQUIRE(u.ctx().store().beginGesture("Hold").ok());
  u.r.link->stop();
  u.r.run(4);
  REQUIRE(u.r.link->takeWaits());
  u.r.link->endRecording();  // the gesture is open: the take still waits
  CHECK(u.r.link->takeWaits());
  CHECK(u.r.link->recordCommits() == 1);
  if (titled) CHECK_FALSE(u.ctx().dirty());
  REQUIRE(u.ctx().store().cancelGesture().ok());
  u.r.link->endRecording();  // (no block and no poll in between)
  CHECK_FALSE(u.r.link->takeWaits());
  CHECK(u.r.link->recordCommits() == 2);
  CHECK(u.ctx().dirty());
  CHECK(samplesOf(*u.ctx().doc()).size() == 2);
  CHECK(u.ctx().missingSamples().empty());
  u.r.link->endRecording();
  CHECK(u.r.link->recordCommits() == 2);  // once
}

TEST_CASE("app-7: a take that waits does not go into the project that replaces its own") {
  Untitled u;
  REQUIRE(u.ctx().saveProjectAs((u.r.dir / "Song").string()).ok());
  u.r.link->record(0);
  u.r.run(200);
  REQUIRE(u.ctx().store().beginGesture("Hold").ok());
  u.r.link->stop();
  u.r.run(4);
  REQUIRE(u.r.link->takeWaits());
  u.ctx().newProject();
  u.r.link->endRecording();
  CHECK_FALSE(u.r.link->takeWaits());
  CHECK(u.r.link->recordCommits() == 1);
  CHECK(samplesOf(*u.ctx().doc()).empty());
  CHECK(wavsIn(u.r.dir / "Song" / "samples" / "recorded") == 2);  // its file stays
}

TEST_CASE("app-6: a copy that came out short or cannot be flushed is an error: it goes, the original stays") {
  Rig r;
  fs::create_directories(r.dir);
  const fs::path from = r.dir / "take", to = r.dir / "copy";
  std::ofstream(from, std::ios::binary) << "0123456789";
  HANDLE held = INVALID_HANDLE_VALUE;
  bool shortCopy = false;
  SUBCASE("short") { shortCopy = true; }
  SUBCASE("not flushed") {}
  const Status s = copyToNewFile(from, to, [&](const fs::path&, const fs::path& at) {
    std::ofstream(at, std::ios::binary) << (shortCopy ? "01234" : "0123456789");
    // Held so that nobody else can open it for writing, as the flush must; it can be deleted.
    if (!shortCopy) held = CreateFileW(at.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    return true;
  });
  if (held != INVALID_HANDLE_VALUE) CloseHandle(held);
  CHECK_FALSE(s.ok());
  CHECK_FALSE(fs::exists(to));
  CHECK(Untitled::read(from) == "0123456789");
}

// M6 review C1 path A (probe_unsaved_delete A): the WAV's path was fixed in the untitled folder at Record; the project
// is saved while it records, so the take is committed into a titled project.
TEST_CASE("M6 review C1: a take still recording when the untitled project is saved goes into the project; New + quit keep it") {
  Rig r;
  const TrackId t = r.audioTrack(AudioInput{0, 1});
  r.arm(t);
  r.start();
  Attached a(r);
  r.link->flush();
  r.run(10);
  r.link->record(0);
  r.run(300);
  const fs::path song = r.dir / "SongA";
  REQUIRE(a.ctx.saveProjectAs(song.string()).ok());  // its file is being written: it stays until the commit
  r.run(300);
  r.link->stop();
  r.run(4);
  REQUIRE(r.link->recordCommits() == 1);
  const SampleRef ref = a.sampleOf(t);  // a copy: the snapshot goes with New
  CHECK_FALSE(isAbsoluteSamplePath(ref.path));  // in the project, project-relative
  const fs::path wav = song / u8p(ref.path);
  REQUIRE(fs::exists(wav));
  auto w = media::readWav(wav);
  REQUIRE(w.ok());
  CHECK(static_cast<int64_t>(w.value().frames()) == ref.frames);
  REQUIRE(a.ctx.saveProject().ok());
  a.ctx.newProject();
  CHECK(a.ctx.confirmQuit([] {}));
  CHECK(fs::exists(wav));
  // The saved project plays it from the project folder.
  REQUIRE(a.ctx.openProject(song.string()).ok());
  CHECK(a.sampleOf(t).path == ref.path);
}

// M6 review C1 path B (probe_unsaved_delete B): the take's snapshot was not current at the first save.
TEST_CASE("M6 review C1: record, undo, Save As, redo, Save: the redone take is in the project; New + quit keep it") {
  Rig r;
  const TrackId t = r.audioTrack(AudioInput{0, 1});
  r.arm(t);
  r.start();
  Attached a(r);
  r.link->flush();
  r.run(10);
  r.link->record(0);
  r.run(300);
  r.link->stop();
  r.run(4);
  REQUIRE(r.link->recordCommits() == 1);
  const fs::path unsaved = u8p(a.sampleOf(t).path);
  REQUIRE(a.ctx.undo());
  const fs::path song = r.dir / "SongB";
  REQUIRE(a.ctx.saveProjectAs(song.string()).ok());
  REQUIRE(a.ctx.redo());
  const SampleRef ref = a.sampleOf(t);
  CHECK_FALSE(isAbsoluteSamplePath(ref.path));  // the redo snapshot was remapped too
  const fs::path wav = song / u8p(ref.path);
  CHECK(fs::exists(wav));
  CHECK_FALSE(fs::exists(unsaved));
  REQUIRE(a.ctx.saveProject().ok());
  a.ctx.newProject();
  CHECK(a.ctx.confirmQuit([] {}));
  CHECK(fs::exists(wav));
}

// M6 review H1 (probe_unsaved_delete C): a project inside the unsaved folders would be deleted with them.
TEST_CASE("M6 review H1: Save As inside the unsaved root is refused; a project opened from inside an untitled folder keeps it") {
  Rig r;
  r.start();
  Attached a(r);
  const fs::path root = u8p(r.link->unsavedRoot());
  CHECK_FALSE(a.ctx.saveProjectAs((root / "SongC").string()).ok());
  CHECK_FALSE(a.ctx.saveProjectAs(root.string()).ok());
  CHECK_FALSE(a.ctx.saveProjectAs((u8p(a.ctx.unsavedRecordingDir()) / "Deep" / "SongC").string()).ok());
  std::string upper = (root / "SongD").string();
  for (char& c : upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  CHECK_FALSE(a.ctx.saveProjectAs(upper).ok());  // Windows paths ignore case
  CHECK_FALSE(fs::exists(root / "SongC"));
  CHECK(a.ctx.projectDir().empty());
  // A project copied by hand into the untitled document's folder and opened from there: the Open discards the
  // untitled document, but its folder now holds the open project: kept.
  REQUIRE(a.ctx.saveProjectAs((r.dir / "Elsewhere").string()).ok());
  a.ctx.newProject();
  const fs::path folder = u8p(a.ctx.unsavedRecordingDir());
  fs::create_directories(folder);
  fs::copy(r.dir / "Elsewhere", folder / "Inside", fs::copy_options::recursive);
  REQUIRE(a.ctx.openProject((folder / "Inside").string()).ok());
  CHECK(fs::exists(folder / "Inside"));
  CHECK(a.ctx.unsavedFolderInUse(folder.string(), true));
}

// M6 review L11 (probe_record_link 2): same name, same input, same second.
TEST_CASE("M6 review L11: two armed tracks with the same name on one input record two files") {
  Rig r;
  const TrackId a = r.audioTrack(AudioInput{0, 1});
  const TrackId b = r.audioTrack(AudioInput{0, 1});
  r.dispatch(RenameTrack{a, "Vox"});
  r.dispatch(RenameTrack{b, "Vox"});
  r.arm(a);
  r.arm(b);
  r.start();
  r.link->flush();
  r.run(10);
  r.link->record(0);
  r.run(1500);
  r.link->stop();
  r.run(4);
  REQUIRE(r.link->recordCommits() == 1);
  const AudioClip& ca = *r.track(a).clips.at(0).audio;
  const AudioClip& cb = *r.track(b).clips.at(0).audio;
  const SampleRef& sa = r.sampleOf(ca);
  const SampleRef& sb = r.sampleOf(cb);
  CHECK(sa.path != sb.path);
  const media::WavData wa = readTake(r, ca);
  const media::WavData wb = readTake(r, cb);
  CHECK(wa.frames() == 96000);
  CHECK(wb.frames() == 96000);
  CHECK(wa.channels[0] == wb.channels[0]);
}

// M6 review M4 / M5 at the record commit: a note keeps the identity it was played with, whatever the track's note
// input mode or its tuning is when the session ends.
TEST_CASE("M6 review M4 / M5: recorded notes keep their played identity across a mode and a tuning change before Stop") {
  for (const NoteInputMode mode : {NoteInputMode::Hz, NoteInputMode::Keys}) {
    CAPTURE(static_cast<int>(mode));
    Rig r;
    const TrackId t = midiTrack(r, World::Edo31, mode);
    r.start();
    r.link->setLivePorts({"Port"}, {2.0f});
    r.link->flush();
    r.silentInput = true;
    r.run(10);
    auto before = buildInputPitchMap(*r.store.current(), t);
    REQUIRE(before.ok());
    const uint8_t k1 = 78;
    const InputPitch played = (*before)->at(k1);
    REQUIRE(played.mapped);
    engine::LivePorts& ports = *r.link->livePorts();
    r.link->record(0);
    REQUIRE(ports.push(0, midi(0xE0, 0, 0x50)));  // +50 cents
    r.run(2);
    REQUIRE(ports.push(0, midi(0x90, k1, 100)));
    r.run(100);
    REQUIRE(ports.push(0, midi(0x80, k1, 40)));
    REQUIRE(ports.push(0, midi(0xE0, 0, 0x40)));
    r.run(20);
    // Before Stop: the other note world, and another tuning (12-EDO).
    r.dispatch(SetNoteInput{t, NoteInput{mode == NoteInputMode::Hz ? NoteInputMode::Keys : NoteInputMode::Hz, InputKeyMap::Tuning}});
    TuningId tid;
    for (const auto& s : *r.store.current()->tunings)
      if (s->name == "t") tid = s->id;
    r.dispatch(SetTuningDef{tid, TuningDef{}});
    r.run(20);
    r.link->stop();
    r.run(4);
    REQUIRE(r.link->recordCommits() == 1);
    const Track& tr = r.track(t);
    REQUIRE(tr.clips.size() == 1);
    const std::vector<Note> notes(tr.clips[0].clip->notes.begin(), tr.clips[0].clip->notes.end());
    REQUIRE(notes.size() == 1);
    if (mode == NoteInputMode::Keys) {
      CHECK(notes[0].pitch == played.id);  // the key's degree, the bend not frozen in
    } else {
      REQUIRE(notes[0].pitch.kind() == tuning::PitchKind::Cents);
      CHECK(notes[0].pitch.cents() == played.id.cents() + 50.0);  // exactly what the note-on played
      const double want = 1200.0 * std::log2(played.hz * std::exp2(50.0 / 1200.0) / worldDef(World::Edo31).referenceHz);
      CHECK(std::fabs(notes[0].pitch.cents() - want) < 0.001);
    }
  }
}

// ---- VP.10: MPE bends recorded as note pitch curves -------------------------------------------------------------------

TEST_CASE("VP.10 recording: bendCurve keeps the played pitch within 1 cent at most one point per 5 ms") {
  using app::BendPoint;
  // A held pitch: one point.
  auto c = app::bendCurve(100, 25.0f, {}, 9000, 96, 240, 1.0);
  REQUIRE(c.size() == 1);
  CHECK(c[0].sample == 100);
  CHECK(c[0].cents == 25.0f);
  // A jump: held, the played 96-frame glide exactly, then held (the curve holds its last point).
  const std::vector<BendPoint> jump{{1000, 100.0f}};
  c = app::bendCurve(0, 0.0f, jump, 5000, 96, 48, 1.0);
  REQUIRE(c.size() == 3);
  CHECK(c[1].sample == 1000);
  CHECK(c[1].cents == 0.0f);
  CHECK(c[2].sample == 1096);
  CHECK(c[2].cents == 100.0f);
  // Never closer than the floor: the glide's end then falls on the played pitch 1 ms later.
  c = app::bendCurve(0, 0.0f, jump, 5000, 96, 240, 1.0);
  REQUIRE(c.size() == 3);
  CHECK(c[2].sample == 1240);
  // A dense, smooth movement (a step every 32 frames, a 6 Hz sine of 150 cents): within 1 cent of the played pitch,
  // gliding as the live input glides, fewer than one point per 5 ms.
  std::vector<BendPoint> steps;
  for (int64_t s = 32; s < 48000; s += 32)
    steps.push_back({s, static_cast<float>(150.0 * std::sin(2.0 * 3.14159265358979 * 6.0 * static_cast<double>(s) / 48000.0))});
  c = app::bendCurve(0, 0.0f, steps, 48000, 96, 48, 1.0);
  CHECK(c.size() < 48000 / 240);
  CHECK(c.size() > 20);
  for (size_t i = 1; i < c.size(); ++i) CHECK(c[i].sample - c[i - 1].sample >= 48);
  // The played pitch, simulated per sample (each step glides linearly in cents over 96 frames from where it was).
  double cur = 0.0, from = 0.0, to = 0.0;
  int64_t at = 0;
  size_t next = 0, seg = 0;
  double worst = 0.0;
  for (int64_t s = 0; s < 48000; ++s) {
    cur = from + (to - from) * std::min(1.0, static_cast<double>(s - at) / 96.0);  // a new glide starts from here
    if (next < steps.size() && steps[next].sample == s) {
      from = cur;
      to = steps[next++].cents;
      at = s;
    }
    while (seg + 1 < c.size() && c[seg + 1].sample <= s) ++seg;
    const double v = seg + 1 < c.size()
                         ? c[seg].cents + (c[seg + 1].cents - c[seg].cents) * static_cast<double>(s - c[seg].sample) /
                                              static_cast<double>(c[seg + 1].sample - c[seg].sample)
                         : c[seg].cents;
    worst = std::max(worst, std::fabs(v - cur));
  }
  MESSAGE("bendCurve: " << c.size() << " points for 1 s, worst " << worst << " cents");
  CHECK(worst <= 1.0 + 1e-4);
}

TEST_CASE("VP.10 recording: MPE notes bent after their note-on record pitch curves; playback = the live pitch (1 cent)") {
  for (const NoteInputMode mode : {NoteInputMode::Keys, NoteInputMode::Hz}) {
    CAPTURE(static_cast<int>(mode));
    Rig r;
    const TrackId t = midiTrack(r, World::Edo31, mode);
    r.start();
    r.link->setLivePorts({"Port"}, {2.0f}, {engine::LiveMpe::On});  // the lower zone, members bend 48 semitones
    r.link->flush();
    r.silentInput = true;
    r.run(10);
    engine::LivePorts& ports = *r.link->livePorts();
    // The wheel of channel index `ch` at `cents` of the 48-semitone member range, as the engine reads it (14 bits).
    auto wheel = [](uint8_t ch, double cents) {
      const int32_t v = std::clamp(static_cast<int32_t>(std::lround(8192.0 + cents / 4800.0 * 8192.0)), 0, 16383);
      return std::pair<engine::RawMidi, double>{midi(static_cast<uint8_t>(0xE0 | ch), static_cast<uint8_t>(v & 127),
                                                     static_cast<uint8_t>(v >> 7)),
                                                (v - 8192) / 8192.0 * 4800.0};
    };
    std::vector<std::pair<int64_t, double>> steps;  // note 1's bends (song sample relative to the record start, cents)
    double onBend = 0.0;
    std::vector<float> live;
    r.link->record(0);
    const uint32_t kOn = 10, kHold = 400, kOff = 800;
    const double kHeld = 73.0;
    for (uint32_t b = 0; b < 850; ++b) {
      if (b == 9) {  // before the note-on: frozen in by Hz mode, the curve's start in Keys mode
        const auto [m, c] = wheel(1, 30.0);
        REQUIRE(ports.push(0, m));
        onBend = c;
      }
      if (b == kOn) {
        REQUIRE(ports.push(0, midi(0x91, 69, 100)));  // member channel 2
        REQUIRE(ports.push(0, midi(0x92, 64, 100)));  // member channel 3: its own, short bend
      }
      if (b == kOn + 2) REQUIRE(ports.push(0, wheel(2, -40.0).first));
      if (b == kOn + 5) REQUIRE(ports.push(0, midi(0x82, 64, 64)));
      if (b >= 20 && b < kHold) {  // a 4 Hz vibrato of 100 cents around the note-on bend, one message per block
        const double x = 30.0 + 100.0 * std::sin(2.0 * 3.14159265358979 * 4.0 * (b - 20) * kBlock / kRate);
        const auto [m, c] = wheel(1, x);
        REQUIRE(ports.push(0, m));
        if (c != (steps.empty() ? onBend : steps.back().second))  // the wheel where it was moves nothing
          steps.push_back({static_cast<int64_t>(b) * kBlock, c});
      }
      if (b == kHold) {
        const auto [m, c] = wheel(1, kHeld);
        REQUIRE(ports.push(0, m));
        steps.push_back({static_cast<int64_t>(b) * kBlock, c});
      }
      if (b == kOff) REQUIRE(ports.push(0, midi(0x81, 69, 64)));
      r.run(1, &live);
    }
    r.link->stop();
    r.run(4);
    REQUIRE(r.link->recordCommits() == 1);
    const Track& tr = r.track(t);
    REQUIRE(tr.clips.size() == 1);
    const NoteClip& c = *tr.clips[0].clip;
    const std::vector<Note> notes(c.notes.begin(), c.notes.end());
    REQUIRE(notes.size() == 2);
    const Note& n1 = notes[0].start + notes[0].length > notes[1].start + notes[1].length ? notes[0] : notes[1];
    const Note& n2 = &n1 == &notes[0] ? notes[1] : notes[0];
    const NoteCurves* c1 = findNoteCurves(c, n1.id);
    const NoteCurves* c2 = findNoteCurves(c, n2.id);
    REQUIRE(c1 != nullptr);
    REQUIRE(c2 != nullptr);
    REQUIRE_FALSE(c2->pitch.empty());
    CHECK(c2->pitch.back().value == doctest::Approx(wheel(2, -40.0).second).epsilon(1e-4));  // relative to 0 (no on-bend)
    const double base = mode == NoteInputMode::Hz ? onBend : 0.0;  // Hz: the note-on bend is in the identity
    REQUIRE_FALSE(c1->pitch.empty());
    CHECK(c1->pitch.front().tick == 0);
    CHECK(c1->pitch.front().value == doctest::Approx(onBend - base).epsilon(1e-4));
    const TempoMap& tm = r.store.current()->timeline->tempoMap;
    // Decimated: fewer than one point per 5 ms of the note, none closer than 1 ms.
    const Ticks oneMs = static_cast<Ticks>(std::floor(tm.samplesToTicks(48, kRate))) - 1;
    for (size_t i = 1; i < c1->pitch.size(); ++i) CHECK(c1->pitch[i].tick - c1->pitch[i - 1].tick >= oneMs);
    CHECK(static_cast<double>(c1->pitch.size()) < tm.ticksToSeconds(n1.length) / 0.005);
    // The curve against the live pitch, simulated per sample from the messages (2-ms glides, as the engine plays them).
    const Ticks n1Start = c.start + n1.start;
    const int64_t s0 = tm.ticksToSamples(n1Start, kRate), s1 = tm.ticksToSamples(n1Start + n1.length, kRate);
    double cur = onBend, from = onBend, to = onBend, worst = 0.0;
    int64_t at = 0;
    size_t next = 0, seg = 0;
    for (int64_t s = s0; s < s1; ++s) {
      cur = from + (to - from) * std::min(1.0, static_cast<double>(s - at) / 96.0);  // a new glide starts from here
      if (next < steps.size() && steps[next].first == s) {
        from = cur;
        to = steps[next++].second;
        at = s;
      }
      const double tick = tm.samplesToTicks(s, kRate) - static_cast<double>(n1Start);
      const auto& p = c1->pitch;
      while (seg + 1 < p.size() && static_cast<double>(p[seg + 1].tick) <= tick) ++seg;
      const double v = seg + 1 < p.size() && tick > static_cast<double>(p[seg].tick)
                           ? p[seg].value + (p[seg + 1].value - p[seg].value) * (tick - static_cast<double>(p[seg].tick)) /
                                                static_cast<double>(p[seg + 1].tick - p[seg].tick)
                           : p[seg].value;
      worst = std::max(worst, std::fabs(v - (cur - base)));
    }
    MESSAGE("recorded curve: " << c1->pitch.size() << " points, worst " << worst << " cents from the live pitch");
    CHECK(worst <= 1.0);
    // Playback: the held stretch sounds at the live pitch (the vibrato's points within 1 cent by the check above).
    r.dispatch(SetTrackMonitor{t, MonitorMode::Off});
    r.run(20);
    r.link->play(0);
    std::vector<float> played;
    r.run(850, &played);
    r.link->stop();
    r.run(2);
    const double hold0 = (kHold + 30) * kBlock / kRate, hold1 = (kOff - 10) * kBlock / kRate;
    const double liveHz = hzOf(live, hold0, hold1);
    const double playHz = hzOf(played, hold0, hold1);
    MESSAGE("held bend: live " << liveHz << " Hz, playback " << playHz << " Hz");
    CHECK(std::fabs(1200.0 * std::log2(playHz / liveHz)) < 1.0);
  }
}

// ---- VP.10b: per-note pressure / timbre ---------------------------------------------------------------------------

namespace {

// A MIDI track (12-EDO, Keys) whose instrument plays one of its voice signals as DC (test_blocks' probe: the track's
// output is K · Σ `atom` over the sounding voices), armed.
TrackId probeTrack(Rig& r, std::string_view atom) {
  IdSource& ids = r.store.ids();
  const TrackId track = ids.track();
  Batch b{"probe", {}};
  b.commands.push_back(AddTrack{playback_fixture::track(track, TrackKind::Midi, "Probe"), {}, kAppend});
  r.dispatch(b);
  playback_fixture::wireSeries(r.store);
  (void)test_blocks::addProbeInstrument(r.store, track, atom);
  r.arm(track);
  return track;
}

double meanOf(const std::vector<float>& x, size_t from, size_t to) {
  double s = 0.0;
  for (size_t i = from; i < to; ++i) s += x[i];
  return s / static_cast<double>(to - from);
}

// The voice's value per sample from live steps (each a target reached by a linear glide over `ramp` samples from
// wherever it was): what the live input played (VP.10b: Pressure / Timbre events gliding over bendRampMs).
std::vector<double> playedSteps(double start, const std::vector<std::pair<int64_t, double>>& steps, int64_t s0, int64_t s1,
                                double ramp) {
  std::vector<double> out;
  double cur = start, from = start, to = start;
  int64_t at = s0;
  size_t next = 0;
  for (int64_t s = s0; s < s1; ++s) {
    cur = from + (to - from) * std::min(1.0, static_cast<double>(s - at) / ramp);
    if (next < steps.size() && steps[next].first == s) {
      from = cur;
      to = steps[next++].second;
      at = s;
    }
    out.push_back(cur);
  }
  return out;
}

// A note curve's value at a fractional tick (linear, held outside).
double curveAt(const std::vector<Breakpoint>& p, double tick) {
  if (p.empty()) return 0.0;
  if (tick <= static_cast<double>(p.front().tick)) return p.front().value;
  for (size_t i = 1; i < p.size(); ++i)
    if (tick < static_cast<double>(p[i].tick))
      return p[i - 1].value + (p[i].value - p[i - 1].value) * (tick - static_cast<double>(p[i - 1].tick)) /
                                  static_cast<double>(p[i].tick - p[i - 1].tick);
  return p.back().value;
}

}  // namespace

TEST_CASE("VP.10b recording: MPE pressure / CC 74 record as curves within half a step; playback = the live level") {
  for (const char* atom : {"voice.pressure", "voice.timbre"}) {
    const std::string name(atom);
    CAPTURE(name);
    const bool pressure = std::string_view(atom) == "voice.pressure";
    Rig r;
    const TrackId t = probeTrack(r, atom);
    r.start();
    r.link->setLivePorts({"Port"}, {2.0f}, {engine::LiveMpe::On});
    r.link->flush();
    r.silentInput = true;
    r.run(10);
    engine::LivePorts& ports = *r.link->livePorts();
    auto expr = [&](uint8_t v) { return pressure ? midi(0xD1, v, 0) : midi(0xB1, 74, v); };
    std::vector<std::pair<int64_t, double>> steps;  // (song sample from the record start, value)
    const uint8_t onValue = 40;
    std::vector<float> live;
    r.link->record(0);
    const uint32_t kOn = 10, kHold = 400, kOff = 800;
    const uint8_t kHeld = 100;
    uint8_t last = onValue;
    for (uint32_t b = 0; b < 850; ++b) {
      if (b == kOn - 1) REQUIRE(ports.push(0, expr(onValue)));  // before the note-on: its start value (MPE)
      if (b == kOn) REQUIRE(ports.push(0, midi(0x91, 69, 100)));
      if (b >= 20 && b < kHold) {  // a 2 Hz swell, one message per block (most of them repeats: nothing moves then)
        const auto v = static_cast<uint8_t>(std::lround(64.0 + 60.0 * std::sin(2.0 * 3.14159265358979 * 2.0 * (b - 20) * kBlock / kRate)));
        REQUIRE(ports.push(0, expr(v)));
        if (v != last) steps.push_back({static_cast<int64_t>(b) * kBlock, v / 127.0});
        last = v;
      }
      if (b == kHold) {
        REQUIRE(ports.push(0, expr(kHeld)));
        steps.push_back({static_cast<int64_t>(b) * kBlock, kHeld / 127.0});
      }
      if (b == kOff) REQUIRE(ports.push(0, midi(0x81, 69, 64)));
      r.run(1, &live);
    }
    r.link->stop();
    r.run(4);
    REQUIRE(r.link->recordCommits() == 1);
    const Track& tr = r.track(t);
    REQUIRE(tr.clips.size() == 1);
    const NoteClip& c = *tr.clips[0].clip;
    const std::vector<Note> notes(c.notes.begin(), c.notes.end());
    REQUIRE(notes.size() == 1);
    const NoteCurves* nc = findNoteCurves(c, notes[0].id);
    REQUIRE(nc != nullptr);
    const std::vector<Breakpoint>& curve = pressure ? nc->pressure : nc->timbre;
    CHECK((pressure ? nc->timbre : nc->pressure).empty());  // the other never moved
    CHECK(nc->pitch.empty());
    REQUIRE_FALSE(curve.empty());
    CHECK(curve.front().tick == 0);
    CHECK(curve.front().value == doctest::Approx(onValue / 127.0));
    CHECK(curve.back().value == doctest::Approx(kHeld / 127.0));
    // Decimated by the error (Q327's rule): fewer points than steps, none closer than 1 ms.
    const TempoMap& tm = r.store.current()->timeline->tempoMap;
    const Ticks oneMs = static_cast<Ticks>(std::floor(tm.samplesToTicks(48, kRate))) - 1;
    for (size_t i = 1; i < curve.size(); ++i) CHECK(curve[i].tick - curve[i - 1].tick >= oneMs);
    CHECK(curve.size() < steps.size());
    // The curve against the live value per sample (2-ms glides): within half a MIDI step.
    const Ticks n0 = c.start + notes[0].start;
    const int64_t s0 = tm.ticksToSamples(n0, kRate), s1 = tm.ticksToSamples(n0 + notes[0].length, kRate);
    const std::vector<double> want = playedSteps(onValue / 127.0, steps, s0, s1, 96.0);
    double worst = 0.0;
    for (int64_t s = s0; s < s1; ++s)
      worst = std::max(worst, std::fabs(curveAt(curve, tm.samplesToTicks(s, kRate) - static_cast<double>(n0)) -
                                        want[static_cast<size_t>(s - s0)]));
    MESSAGE(std::string(atom) << ": " << curve.size() << " points for " << steps.size() << " steps, worst " << worst * 127.0
                 << " MIDI steps from the live value");
    CHECK(worst <= 0.5 / 127.0 + 1e-6);
    // Playback: the probe's level follows the recorded curve as it followed the live messages.
    r.dispatch(SetTrackMonitor{t, MonitorMode::Off});
    r.run(20);
    r.link->play(0);
    std::vector<float> played;
    r.run(850, &played);
    r.link->stop();
    r.run(2);
    const auto at = [](uint32_t block) { return static_cast<size_t>(block) * kBlock; };
    const double liveHeld = meanOf(live, at(kHold + 30), at(kOff - 10));
    const double playHeld = meanOf(played, at(kHold + 30), at(kOff - 10));
    REQUIRE(std::fabs(liveHeld) > 1e-4);
    MESSAGE("held: live " << liveHeld << ", playback " << playHeld);
    CHECK(std::fabs(playHeld - liveHeld) <= 1e-4 * std::fabs(liveHeld));
    // Through the swell: the same level within ~1.5 % of its scale (half a step of the curve plus the playhead's
    // sub-block offset against the live notes).
    const double K = liveHeld / (kHeld / 127.0);
    double swell = 0.0;
    for (size_t i = at(60); i < at(kHold - 20); ++i) swell = std::max(swell, std::fabs(static_cast<double>(played[i] - live[i])));
    MESSAGE("swell: worst " << swell / K * 127.0 << " MIDI steps between live and playback");
    CHECK(swell <= 0.015 * std::fabs(K));
  }
}

// BR22.M (audit document-8): a take was played against the groove as it sounded: it stands where it was recorded.
TEST_CASE("BR22.M recording: an audio take on a grooved track plays back where it was played, whole and split") {
  Rig r;
  const TrackId t = r.audioTrack(AudioInput{0, 1});
  r.arm(t);
  GrooveLayers swing;
  swing.beat = grooveSwing(grooveDivide(kPpq, 2), 1.0 / 3.0);  // the off-beat 8ths a third of an 8th late
  groove_test::trackGroove(r.store, t, {groove_test::section({0, 32 * kPpq}, swing)});
  r.start();
  r.link->flush();
  r.link->record(kPpq / 2);  // from an off-beat
  r.run(1500);
  r.link->stop();
  r.run(4);
  REQUIRE(r.link->recordCommits() == 1);
  REQUIRE(r.track(t).clips.size() == 1);
  const AudioClip c = *r.track(t).clips[0].audio;
  REQUIRE(c.start == kPpq / 2);
  const media::WavData w = readTake(r, c);
  r.dispatch(SetTrackMonitor{t, MonitorMode::Off});
  r.silentInput = true;
  for (const bool split : {false, true}) {
    CAPTURE(split);
    if (split) {  // on the next off-beat
      const ClipRef ref{t, r.track(t).clips[0].id};
      const Ticks at = kPpq + kPpq / 2;
      auto e = ops::splitClips(*r.store.current(), r.store.ids(), std::span<const ClipRef>(&ref, 1), std::span<const Ticks>(&at, 1));
      r.apply(e);
    }
    r.link->flush();
    REQUIRE(r.link->waitForSamples());
    r.run(100);
    r.link->play(0);
    std::vector<float> out;
    r.run(1500, &out);
    r.link->stop();
    r.run(20);
    const int64_t s0 = r.sampleAt(kPpq / 2), cut = r.sampleAt(kPpq + kPpq / 2);
    const double g = out[static_cast<size_t>(s0 + 5000)] / w.channels[0][5000];
    CHECK(std::fabs(g) > 0.3);
    double worst = 0.0;
    for (int64_t k = s0 + 1000; k < s0 + 60000; ++k)
      if (std::llabs(k - cut) > 1000)
        worst = std::max(worst, std::fabs(out[static_cast<size_t>(k)] - g * w.channels[0][static_cast<size_t>(k - s0)]));
    CHECK(worst < 1e-6);
  }
}
