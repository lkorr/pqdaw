// DR.3 (docs/plans/DR.md "DR.3"; pq/engine/drum_seq.h, lower.h "Note devices"): a Drum Sequencer → Drum Sampler on
// one MIDI track through the real path (ProjectLink: the lowering, the note chain, the timeline, the voices, the
// pinned samples) —
//   lowering   the chain's stage is a DrumSequencer with its image: the kit's pad keys by role, the track's groove
//              section as a step figure
//   playback   a held note under a 3L 5s groove section plays audio; every drum note sits on a PLAYED step of the
//              figure (the bar / 11 grid at L : s = 2 : 1); the engine's events equal the offline render's
//   the gate   releasing the note stops new drum notes; no gate, no notes
//   edits      a pad's role tag, the groove's hardness and a knob reach the RUNNING stage (a posted image / a param
//              slot): nothing is republished; an untagged kit is silence
//   Flatten    the flattened clip (plain notes on the pad keys) with the device off plays the same notes; undo restores
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <memory>
#include <numbers>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "../document/groove_util.h"
#include "playback_fixture.h"
#include "pq/app/note_stage_render.h"
#include "pq/app/project_link.h"
#include "pq/document/drum_kit.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/groove.h"
#include "pq/document/main_path.h"
#include "pq/document/note_devices.h"
#include "pq/document/note_flatten.h"
#include "pq/document/store.h"
#include "pq/engine/drum_seq.h"
#include "pq/engine/wav_file.h"

using namespace pq;
using namespace pq::doc;

namespace {

namespace fs = std::filesystem;

constexpr double kRate = 48000.0;
constexpr Ticks kBarTicks = 4 * kPpq;
constexpr SampleTime kBar = 96000;  // 4/4 at 120 BPM

std::string utf8(const fs::path& p) {
  const std::u8string s = p.generic_u8string();
  return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

std::vector<float> blip(double hz, double seconds) {  // a decaying sine
  std::vector<float> x(static_cast<size_t>(std::llround(seconds * kRate)));
  for (size_t i = 0; i < x.size(); ++i) {
    const double t = static_cast<double>(i) / kRate;
    x[i] = static_cast<float>(0.6 * std::exp(-t * 40.0) * std::sin(2.0 * std::numbers::pi * hz * t));
  }
  return x;
}

double rms(const std::vector<float>& x, SampleTime from, SampleTime to) {
  double s = 0.0;
  for (SampleTime i = from; i < to; ++i) s += static_cast<double>(x[static_cast<size_t>(i)]) * x[static_cast<size_t>(i)];
  return std::sqrt(s / static_cast<double>(to - from));
}

struct Ev {
  SampleTime song;
  engine::NoteEvent e;
};

// One MIDI track: Drum Sequencer → Drum Sampler (pads 0 … 3 loaded: Kick, Snare, Hat, Crash once tagged), a gate note
// over `gateBars` bars from tick 0.
struct Rig {
  DocumentStore store;
  fs::path dir;
  TrackId track;
  ClipId clip;
  DeviceId drums, seq;
  explicit Rig(const char* name, double gateBars = 4.0, bool tag = true) : dir(fs::temp_directory_path() / name) {
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    auto t = ops::createTrack(*store.current(), store.ids(), TrackKind::Midi);
    edit(t);
    track = t->tracks.at(0);
    std::vector<DeviceId> heads;
    for (const Device* d : mainPath(doc(), *findTrackPtr(doc(), track)).blocks) heads.push_back(d->id);
    if (!heads.empty()) edit(ops::deleteDevices(doc(), heads));
    drums = test_blocks::addModule(store, track, "drum_sampler", 0);
    load(0, blip(70.0, 0.12));
    load(1, blip(330.0, 0.08));
    load(2, blip(3000.0, 0.03));
    load(3, blip(1200.0, 0.3));
    if (tag) {
      role(0, DrumRole::Kick);
      role(1, DrumRole::Snare);
      role(2, DrumRole::Hat);
      role(3, DrumRole::Crash);
    }
    seq = edit(ops::addDevice(doc(), store.ids(), track, noteDevicePatch("drum_sequencer"), DeviceKind::AudioEffect)).devices.at(0);
    param("humanise", 0.0);
    param("flam", 0.0);
    IdSource& ids = store.ids();
    ClipPtr c = playback_fixture::clip(ids, 0, 8 * kBarTicks,
                                       {playback_fixture::note(ids, 0, static_cast<Ticks>(std::llround(gateBars * kBarTicks)), 0)}, "Gate");
    clip = c->id;
    REQUIRE(store.dispatch(AddClip{track, c}).ok());
  }
  ~Rig() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  const Project& doc() const { return *store.current(); }
  ops::Edit edit(const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
    return *e;
  }
  DrumPad pad(uint32_t k) const {
    std::optional<DrumKit> kit = drumKitOf(doc(), drums);
    REQUIRE(kit.has_value());
    return kit->pads.at(k);
  }
  void role(uint32_t k, DrumRole r) { edit(ops::setDrumRole(doc(), pad(k).chain, r)); }
  void load(uint32_t k, const std::vector<float>& mono) {
    const fs::path p = dir / ("pad" + std::to_string(k) + ".wav");
    REQUIRE(engine::writeWav(p, {mono}, static_cast<uint32_t>(kRate)).ok());
    SampleRef s;
    s.id = store.ids().sample();
    s.path = utf8(p);
    s.size = fs::file_size(p);
    s.frames = static_cast<int64_t>(mono.size());
    s.rate = kRate;
    s.channels = 1;
    s.displayName = "pad" + std::to_string(k);
    REQUIRE(store.dispatch(Command{AddSample{s}}).ok());
    edit(ops::setSamplerSample(doc(), pad(k).sampler, s.id, std::nullopt, {}));
  }
  void param(const char* name, double value) {
    const NoteParamSpec* s = findNoteDeviceType("drum_sequencer")->param(name);
    REQUIRE(s != nullptr);
    edit(ops::setDeviceParam(doc(), seq, name, noteParamPosition(*s, value)));
  }
  // 3L 5s over the bar, [0, 8 bars), at hardness `h` (1/3: L : s = 2 : 1).
  void groove(float h = 1.0f / 3.0f) {
    const Groove g = grooveSetHardness(grooveSetMos(grooveDivide(kBarTicks, 8), 3, 5), h);
    (void)groove_test::trackGroove(store, track, {GrooveSection{{0, 8 * kBarTicks}, GrooveLayers{g, Groove{}}}});  // GL.5
  }
  // The played samples of the section's steps over `bars` bars (grooveNodes: the document's own derivation).
  std::set<SampleTime> playedSteps(int bars) const {
    std::set<SampleTime> out;
    const Groove& g = trackGroove(doc(), track)->sections.at(0).groove.bar;
    std::vector<Ticks> dst{0};
    for (const GrooveNode& n : grooveNodes(g)) dst.push_back(n.dst);
    for (int b = 0; b < bars; ++b)
      for (const Ticks d : dst) out.insert(doc().timeline->tempoMap.ticksToSamples(b * kBarTicks + d, kRate));
    return out;
  }
  std::unique_ptr<app::ProjectLink> link() const {
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = false;
    c.sampleRate = kRate;
    auto l = app::ProjectLink::create(c, store.current());
    REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
    REQUIRE((*l)->waitForSamples(30.0));
    (*l)->flush();
    return std::move(l.value());
  }
};

// What the track's slot hands its voices in an offline render of `seconds` from the start, and the audio (left).
std::vector<Ev> engineEvents(app::ProjectLink& link, TrackId track, double seconds, std::vector<float>* audio = nullptr) {
  const std::optional<uint32_t> slot = link.eventSlotOf(track);
  REQUIRE(slot.has_value());
  engine::Engine::EventProbe probe;
  probe.entries.reserve(1 << 16);
  link.engine().setEventProbe(*slot, &probe);
  engine::BufferSink sink;
  auto st = link.renderOffline(0, static_cast<uint64_t>(std::llround(seconds * kRate)), sink);
  link.engine().setEventProbe(*slot, nullptr);
  REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
  CHECK(probe.dropped == 0);
  CHECK(link.lastError().empty());
  if (audio != nullptr) *audio = sink.channels.at(0);
  std::vector<Ev> out;
  for (const auto& en : probe.entries)
    if (en.song >= 0) out.push_back({en.song, en.e});
  return out;
}
std::vector<Ev> engineEvents(const Rig& r, double seconds, std::vector<float>* audio = nullptr) {
  auto link = r.link();
  return engineEvents(*link, r.track, seconds, audio);
}

struct On {
  SampleTime at;
  int key;
  float velocity;
  friend bool operator==(const On&, const On&) = default;
  friend auto operator<=>(const On&, const On&) = default;
};
std::vector<On> ons(const std::vector<Ev>& v, bool stage, SampleTime until = INT64_MAX) {
  std::vector<On> r;
  for (const Ev& x : v)
    if (x.e.kind == engine::NoteEventKind::NoteOn && engine::isStageNoteId(x.e.noteId) == stage && x.song < until)
      r.push_back({x.song, x.e.key, x.e.velocity * x.e.gain});
  std::sort(r.begin(), r.end());
  return r;
}

app::TrackNoteRender offline(const Rig& r) {
  app::NoteStageRenderOptions o;
  o.sampleRate = kRate;
  o.keepEvents = true;
  auto res = app::renderTrackNoteStages(r.doc(), r.track, o);
  REQUIRE_MESSAGE(res.ok(), (res.ok() ? std::string() : res.error().message));
  REQUIRE(res->any);
  return std::move(res.value());
}

}  // namespace

// OPT K: the Drum Sequencer is shelved (pq/views/shelved.h): in no tier, by hand with --test-suite=shelved.
TEST_SUITE_BEGIN("shelved");

TEST_CASE("DR.3 drum sequencer: the lowering — a DrumSequencer stage with the kit's keys and the groove's figure") {
  Rig r("pq_dr3_lower");
  r.groove();
  const MainPath path = mainPath(r.doc(), *findTrackPtr(r.doc(), r.track));
  REQUIRE(path.blocks.size() == 2);
  CHECK(path.blocks[0]->id == r.seq);  // before the Drum Sampler
  CHECK(path.blocks[1]->id == r.drums);
  const std::vector<LoweredNoteChain> chains = lowerNoteChains(r.doc());
  REQUIRE(chains.size() == 1);
  REQUIRE(chains[0].stages.size() == 1);
  const LoweredNoteStage& st = chains[0].stages[0];
  CHECK(st.kind == NoteStageKind::DrumSequencer);
  CHECK(st.type == "drum_sequencer");
  CHECK(st.values.size() == static_cast<size_t>(engine::DrumSeqParamId::Count));
  CHECK(st.runtime.size() == st.values.size());  // every param a runtime one: automation, cables
  REQUIRE(st.drum != nullptr);
  const engine::DrumSeqKit& kit = st.drum->kit;
  CHECK(kit.key[static_cast<size_t>(engine::DrumRole::Kick)] == 36);
  CHECK(kit.key[static_cast<size_t>(engine::DrumRole::Snare)] == 37);
  CHECK(kit.key[static_cast<size_t>(engine::DrumRole::Hat)] == 38);
  CHECK(kit.key[static_cast<size_t>(engine::DrumRole::Crash)] == 39);
  CHECK(kit.key[static_cast<size_t>(engine::DrumRole::Ride)] == -1);
  CHECK(kit.toms == 0);
  REQUIRE(st.drum->sections.size() == 1);
  const engine::DrumSeqSection& s = st.drum->sections[0];
  CHECK(s.start == 0);
  CHECK(s.end == 8 * kBarTicks);
  CHECK(s.period == kBarTicks);
  CHECK(s.n == 8);
  for (int k = 0; k < 8; ++k) CHECK(s.src[static_cast<size_t>(k)] == k * kBarTicks / 8);
  int longs = 0;
  for (int k = 0; k < 8; ++k) longs += s.cls[static_cast<size_t>(k)] == 0;
  CHECK(longs == 3);
  // hardness left of centre: the 5 "s" steps are the long ones — class 0 is what sounds longer
  r.groove(-1.0f / 3.0f);
  const std::vector<LoweredNoteChain> flipped = lowerNoteChains(r.doc());
  REQUIRE(flipped.at(0).stages.at(0).drum != nullptr);
  longs = 0;
  for (int k = 0; k < 8; ++k) longs += flipped[0].stages[0].drum->sections.at(0).cls[static_cast<size_t>(k)] == 0;
  CHECK(longs == 5);
  CHECK(chains[0].sameStructure(flipped[0]));
  CHECK_FALSE(chains[0].sameDrum(flipped[0], 0));
  // Toms in pad order (DR.6: the first Tom pad is the highest tom); the second Perc pad is Perc 2
  r.role(4, DrumRole::Tom);
  r.role(6, DrumRole::Tom);
  r.role(5, DrumRole::Perc);
  r.role(7, DrumRole::Perc);
  for (const uint32_t k : {4u, 5u, 6u, 7u}) r.load(k, blip(500.0, 0.02));
  const auto im = drumSeqImage(r.doc(), r.track, r.seq);
  CHECK(im->kit.toms == 2);
  CHECK(im->kit.tomKey[0] == 40);
  CHECK(im->kit.tomKey[1] == 42);
  CHECK(im->kit.key[static_cast<size_t>(engine::DrumRole::Perc)] == 41);
  CHECK(im->kit.key[static_cast<size_t>(engine::DrumRole::Perc2)] == 43);
}

TEST_CASE("DR.3 drum sequencer: a held note under a 3L 5s section plays audio, the notes on the played steps; "
          "engine == offline; the gate's end stops it") {
  Rig r("pq_dr3_play", 2.5);
  r.groove();
  std::vector<float> audio;
  const std::vector<Ev> eng = engineEvents(r, 8.5, &audio);
  const std::vector<On> got = ons(eng, true);
  REQUIRE(got.size() > 20);
  // every drum note on a played step of the figure (no humanise, no flams; Subdivide's ornaments sit between steps)
  const std::set<SampleTime> steps = r.playedSteps(4);
  CHECK(steps.count(static_cast<SampleTime>(std::llround(2.0 * kBar / 11.0))) == 1);  // L : s = 2 : 1: the bar / 11 grid
  size_t onStep = 0, kicks = 0;
  for (const On& x : got) {
    onStep += steps.count(x.at);
    if (x.key == 36) {
      ++kicks;
      CHECK(steps.count(x.at) == 1);
    }
    CHECK((x.key >= 36 && x.key <= 39));
    CHECK(x.at < static_cast<SampleTime>(2.5 * kBar));  // the gate ended there
  }
  CHECK(kicks >= 4);
  CHECK(onStep * 2 >= got.size());
  CHECK(got.front().at == 0);
  // the gate note itself reaches no voice
  CHECK(ons(eng, false).empty());
  // audio: the kick's blip right after each kick note, silence once the last one-shot has rung out
  CHECK(rms(audio, 0, 4800) > 0.02);
  for (const On& x : got)
    if (x.key == 36) CHECK(rms(audio, x.at, x.at + 2400) > 0.01);
  CHECK(rms(audio, 3 * kBar, 4 * kBar) < 1e-6);
  // the offline render (the roll's ghosts, Flatten) is the same events
  const app::TrackNoteRender off = offline(r);
  std::vector<Ev> offEv;
  for (const engine::TimedNoteEvent& e : off.events.output)
    if (e.song >= 0) offEv.push_back({e.song, e.e});
  CHECK(ons(offEv, true) == got);
  REQUIRE(off.clips.size() == 1);
  CHECK(off.clips[0].notes.size() == got.size());
  // a straight track (no section): the same device plays 16ths
  Rig s("pq_dr3_play_straight", 2.0);
  for (const On& x : ons(engineEvents(s, 4.5), true))
    if (x.key == 36) CHECK(x.at % 6000 == 0);
}

TEST_CASE("DR.3 drum sequencer: a role tag, the groove's hardness and a knob reach the running stage; no kit is silence") {
  Rig r("pq_dr3_edits", 4.0, false);  // pads loaded, none tagged
  r.groove();
  auto link = r.link();
  [[maybe_unused]] const ListenerId sub = r.store.subscribe([&](const StoreEvent& e) { link->onDocumentChange(e); });
  std::vector<float> audio;
  CHECK(ons(engineEvents(*link, r.track, 4.5, &audio), true).empty());
  CHECK(rms(audio, 0, 2 * kBar) < 1e-6);  // no kit: silence, no crash
  const uint64_t publishes = link->stats().noteStagePublishes;
  uint64_t posts = link->stats().noteTablePosts;
  // tag the kick: the running stage gets the new kit (a post, not a republish)
  r.role(0, DrumRole::Kick);
  link->flush();
  CHECK(link->stats().noteTablePosts == posts + 1);
  posts = link->stats().noteTablePosts;
  std::vector<On> a = ons(engineEvents(*link, r.track, 4.5, &audio), true);
  REQUIRE(a.size() >= 4);
  for (const On& x : a) CHECK(x.key == 36);
  CHECK(rms(audio, 0, 4800) > 0.02);
  const std::set<SampleTime> soft = r.playedSteps(4);
  for (const On& x : a) CHECK(soft.count(x.at) == 1);
  // the hardness moves the steps: the same device, the notes on the new played steps (3 : 1 → the bar / 14 grid).
  // The stage's image holds the WRITTEN steps and classes, which a hardness of the same sign leaves alone: the played
  // times come from the track's warp (the sequence image), so nothing is posted …
  r.groove(0.5f);
  link->flush();
  CHECK(link->stats().noteTablePosts == posts);
  // … and a hardness across the centre swaps the length classes: a new image, posted
  r.groove(-0.5f);
  link->flush();
  CHECK(link->stats().noteTablePosts == posts + 1);
  posts = link->stats().noteTablePosts;
  r.groove(0.5f);
  link->flush();
  CHECK(link->stats().noteTablePosts == posts + 1);
  posts = link->stats().noteTablePosts;
  const std::vector<On> b = ons(engineEvents(*link, r.track, 4.5), true);
  const std::set<SampleTime> hard = r.playedSteps(4);
  CHECK(hard != soft);
  REQUIRE(b.size() >= 4);
  for (const On& x : b) CHECK(hard.count(x.at) == 1);
  // a knob writes its slot: Density 2 plays more kicks, nothing posted or republished
  r.param("density", 2.0);
  link->flush();
  const std::vector<On> c = ons(engineEvents(*link, r.track, 4.5), true);
  CHECK(c.size() > b.size());
  CHECK(link->stats().noteTablePosts == posts);
  CHECK(link->stats().noteStagePublishes == publishes);
  // the device switched off: the chain goes, the gate note plays its own key (no pad there: silence)
  r.edit(ops::setDevicesActive(r.doc(), std::array<DeviceId, 1>{r.seq}, false));
  link->flush();
  CHECK(link->stats().noteStagePublishes == publishes + 1);
  CHECK(ons(engineEvents(*link, r.track, 4.5), true).empty());
}

TEST_CASE("DR.3 drum sequencer: Flatten writes plain notes on the pad keys that play the same; one undo restores") {
  Rig r("pq_dr3_flatten", 3.0);
  r.groove();
  r.param("humanise", 0.3);
  r.param("flam", 1.0);
  const std::vector<On> before = ons(engineEvents(r, 8.5), true);
  REQUIRE(before.size() > 20);
  const app::TrackNoteRender off = offline(r);
  CHECK(off.inexact == 0);
  const Snapshot snap = r.store.current();
  r.edit(ops::flattenNoteStages(r.doc(), r.store.ids(), r.track, off.clips));
  CHECK_FALSE(findDevice(r.doc(), r.seq).device->active);
  const NoteClip* flat = nullptr;
  for (const ClipSlot& s : playedClips(*findTrackPtr(r.doc(), r.track))) flat = s.clip.get();
  REQUIRE(flat != nullptr);
  CHECK(flat->notes.size() == before.size());  // the gate note is gone, the drum notes are there
  for (const Note& n : flat->notes) CHECK(n.pitch.kind() == tuning::PitchKind::Degree);
  const std::vector<On> after = ons(engineEvents(r, 8.5), false);
  REQUIRE(after.size() == before.size());
  for (size_t i = 0; i < before.size(); ++i) {
    CAPTURE(i);
    CHECK(after[i].at == before[i].at);
    CHECK(after[i].key == before[i].key);
    CHECK(std::fabs(after[i].velocity - before[i].velocity) < 1e-5f);
  }
  REQUIRE(r.store.undo());
  CHECK(findDevice(r.doc(), r.seq).device->active);
  const NoteClip* back = nullptr;
  const NoteClip* was = nullptr;
  for (const ClipSlot& s : playedClips(*findTrackPtr(r.doc(), r.track))) back = s.clip.get();
  for (const ClipSlot& s : playedClips(*findTrackPtr(*snap, r.track))) was = s.clip.get();
  REQUIRE(back != nullptr);
  REQUIRE(was != nullptr);
  CHECK(back->notes == was->notes);
}

// DS.4: the Drum Sequencer's pitch through the real path — the pads follow it only with the kit's Pitch from notes on.
TEST_CASE("DS.4 drum sequencer: Pitch +1200 c on the snare doubles its rendered rate with Pitch from notes on; off, the "
          "pads play at their recorded pitch (the audio bit-identical to all pitch values 0)") {
  Rig r("pq_ds4_pitch", 2.0);
  for (const char* m : {"mixKick", "mixHat", "mixCrash"}) r.param(m, 0.0);  // the snare alone
  // The zero crossings over 25 ms after the first snare note (pad 2, key 37).
  auto crossings = [&](const std::vector<Ev>& ev, const std::vector<float>& a) {
    SampleTime at = -1;
    for (const On& x : ons(ev, true))
      if (x.key == 37) {
        at = x.at;
        break;
      }
    REQUIRE(at >= 0);
    int n = 0;
    for (SampleTime i = at + 1; i < at + 1200; ++i) n += (a[static_cast<size_t>(i - 1)] < 0.0f) != (a[static_cast<size_t>(i)] < 0.0f);
    return n;
  };
  std::vector<float> base, offUp, onZero, onUp;
  const std::vector<Ev> e0 = engineEvents(r, 4.0, &base);
  const int n0 = crossings(e0, base);
  CHECK(n0 >= 14);  // (330 Hz: ~16 in 25 ms)
  r.param("pitchSnare", 1200.0);  // Pitch from notes off (the default): nothing moves
  (void)engineEvents(r, 4.0, &offUp);
  REQUIRE(offUp.size() == base.size());
  CHECK(offUp == base);
  // On (one undo step), the pitch back at 0: the pads at their key's pitch (the same audio but for the rate's rounding).
  std::optional<DrumKit> kit = drumKitOf(r.doc(), r.drums);
  REQUIRE(kit.has_value());
  CHECK_FALSE(kit->pitchFromNotes());
  r.edit(ops::setDrumPitchFromNotes(r.doc(), r.drums, true));
  CHECK(drumKitOf(r.doc(), r.drums)->pitchFromNotes());
  r.param("pitchSnare", 0.0);
  (void)engineEvents(r, 4.0, &onZero);
  float worst = 0.0f;
  for (size_t i = 0; i < base.size(); ++i) worst = std::max(worst, std::fabs(onZero[i] - base[i]));
  MESSAGE("Pitch from notes on, pitch 0: largest sample difference from off " << worst);
  CHECK(worst < 1e-4f);
  // +1200 c: twice the crossings.
  r.param("pitchSnare", 1200.0);
  const std::vector<Ev> e2 = engineEvents(r, 4.0, &onUp);
  const int n2 = crossings(e2, onUp);
  MESSAGE("snare zero crossings in 25 ms: " << n0 << " at 0 c, " << n2 << " at +1200 c");
  CHECK(static_cast<double>(n2) == doctest::Approx(2.0 * n0).epsilon(0.1));
}

// AF.4: the sequencer does not run while its track sleeps. An edit that wakes the track in the middle of the gate starts the
// pattern again where the song is, not at the loop's next pass.
TEST_CASE("AF.4 drum sequencer: a track that slept, woken in the middle of its gate, plays the pattern on") {
  Rig r("pq_af4_drums", 8.0);
  const auto link = [&] {
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = false;
    c.freeze = true;
    c.sampleRate = kRate;
    c.projectDir = r.dir.string();
    auto l = app::ProjectLink::create(c, r.store.current());
    REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
    REQUIRE((*l)->waitForSamples(30.0));
    (*l)->flush();
    (*l)->setLoop({0, 4 * kBarTicks, true});
    return std::move(l.value());
  };
  const std::unique_ptr<app::ProjectLink> a = link(), b = link();
  const ListenerId sub = r.store.subscribe([&](const StoreEvent& e) {
    a->onDocumentChange(e);
    b->onDocumentChange(e);
  });
  std::vector<float> x, y;
  int64_t time = 0;
  const auto run = [&](SampleTime n) {
    std::vector<float> left(64), right(64);
    for (; n > 0; n -= 64, time += 64)
      for (const auto& [l, to] : {std::pair{a.get(), &x}, std::pair{b.get(), &y}}) {
        float* out[2] = {left.data(), right.data()};
        engine::AudioBlock block;
        block.out = out;
        block.numOut = 2;
        block.frames = 64;
        block.frameTime = time;
        l->engine().process(block);
        to->insert(to->end(), left.begin(), left.end());
        (void)l->playhead();
      }
  };
  using State = app::ProjectLink::TrackSleepState;
  run(64);
  REQUIRE(a->requestSleep(r.track));
  for (int k = 0; k < 100 && a->trackSleep(r.track).state != State::Ready; ++k) {
    REQUIRE(a->waitForFreeze(60.0));
    run(64);
  }
  a->play(0);
  b->play(0);
  x.clear();
  y.clear();
  run(kBar);
  for (int k = 0; k < 20 && a->trackSleep(r.track).state != State::Asleep; ++k) run(kBar);
  REQUIRE_MESSAGE(a->trackSleep(r.track).state == State::Asleep, a->trackSleep(r.track).why);
  // Bar 2 of a lap at least one seam later, a third of a beat in.
  const SampleTime lap = 4 * kBar, now = static_cast<SampleTime>(x.size());
  run((now / lap + 2) * lap + kBar + 8000 - now);
  r.edit({ops::Edit{AddClip{r.track, playback_fixture::clip(r.store.ids(), 100 * kBarTicks, kBarTicks,
                                                            {playback_fixture::note(r.store.ids(), 0, kPpq, 0)}, "far")}}});
  a->flush();
  b->flush();
  const auto from = static_cast<SampleTime>(x.size());
  run(kBar);
  CHECK(a->trackSleep(r.track).state == State::Live);
  run(kBar);
  const double woken = rms(x, from + kBar, from + 2 * kBar), live = rms(y, from + kBar, from + 2 * kBar);
  MESSAGE("the second bar after the edit: " << woken << ", never asleep " << live);
  CHECK(live > 0.01);
  CHECK(woken == doctest::Approx(live).epsilon(0.05));
  r.store.unsubscribe(sub);
}

TEST_SUITE_END();
