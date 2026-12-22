// DR.1 (docs/plans/DR.md "DR.1"; pq/document/drum_kit.h): the Drum Sampler through the real Engine path (ProjectLink:
// the lowering, the pinned samples, the timeline, the voices) —
//   pad key    a drawn note of key 36 + k (12-EDO degree −24 + k: voice.key) plays pad k's sample and no other pad's;
//              a key without a pad is silent; the sample plays at its recorded pitch whatever the note's Hz; to its
//              end whatever the note's length (One-Shot)
//   velocity   level = velocity ^ 1.4
//   mixer      the pad's chain Volume / Pan reach the output
//   voices     a pad's voice ends with its sample (a 1-voice kit without stealing plays the next note once the first
//              has ended, and drops one that comes while it sounds)
//   choke      a closed-hat note cuts the open hat at the note's frame over 3 ms; without the choke group it rings on;
//              the output up to the choking note is the unchoked render sample for sample
//   backends   the JIT plays it as the interpreter does
//   audition   BR.AP: a pad click (ProjectLink::auditionKey) plays only that pad, past a Drum Sequencer in front
//   cones      DQ.1a: a busy 16-pad pattern (overlapping tails, two voice groups, lanes reused) renders the same with
//              the voice cones as without them (a pad a voice does not play is skipped), interpreter and JIT
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

#include "playback_fixture.h"
#include "pq/app/project_link.h"
#include "pq/document/drum_kit.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_instruments.h"
#include "pq/document/main_path.h"
#include "pq/document/note_devices.h"
#include "pq/document/store.h"
#include "pq/engine/wav_file.h"

using namespace pq;
using namespace pq::doc;

namespace {

namespace fs = std::filesystem;

constexpr double kRate = 48000.0;
constexpr Ticks kBeat = kPpq;  // 0.5 s at 120 BPM

std::string utf8(const fs::path& p) {
  const std::u8string s = p.generic_u8string();
  return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

size_t at(double seconds) { return static_cast<size_t>(std::llround(seconds * kRate)); }

std::vector<float> sine(double hz, double amp, double seconds) {
  std::vector<float> x(at(seconds));
  for (size_t i = 0; i < x.size(); ++i) x[i] = static_cast<float>(amp * std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(i) / kRate));
  return x;
}

double rms(const std::vector<float>& x, double from, double to) {
  double s = 0.0;
  for (size_t i = at(from); i < at(to); ++i) s += static_cast<double>(x[i]) * x[i];
  return std::sqrt(s / static_cast<double>(at(to) - at(from)));
}

double hzBetween(const std::vector<float>& x, double from, double to) {
  std::vector<double> c;
  for (size_t i = std::max<size_t>(at(from), 1); i < at(to); ++i)
    if (x[i - 1] < 0.0f && x[i] >= 0.0f) c.push_back(static_cast<double>(i - 1) + x[i - 1] / (x[i - 1] - x[i]));
  REQUIRE(c.size() > 4);
  return (static_cast<double>(c.size()) - 1.0) / ((c.back() - c.front()) / kRate);
}

// One MIDI track whose instrument is a Drum Sampler; pads loaded with mono samples.
struct Kit {
  DocumentStore store;
  fs::path dir;
  TrackId track;
  DeviceId drums;
  explicit Kit(const char* name) : dir(fs::temp_directory_path() / name) {
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    auto t = ops::createTrack(*store.current(), store.ids(), TrackKind::Midi);
    run(t);
    track = t->tracks.at(0);
    std::vector<DeviceId> heads;
    for (const Device* d : mainPath(*store.current(), *findTrackPtr(*store.current(), track)).blocks) heads.push_back(d->id);
    if (!heads.empty()) run(ops::deleteDevices(*store.current(), heads));
    drums = test_blocks::addModule(store, track, "drum_sampler", 0);
  }
  ~Kit() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  void run(const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
  }
  DrumKit kit() const {
    std::optional<DrumKit> k = drumKitOf(*store.current(), drums);
    REQUIRE(k.has_value());
    return *k;
  }
  DrumPad pad(uint32_t k) const { return kit().pads.at(k); }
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
    run(ops::setSamplerSample(*store.current(), pad(k).sampler, s.id, std::nullopt, {}));
  }
  // {key, start beat, length beats, velocity}
  void notes(const std::vector<std::array<double, 4>>& ns) {
    IdSource& ids = store.ids();
    std::vector<Note> n;
    for (const auto& x : ns)
      n.push_back(playback_fixture::note(ids, static_cast<Ticks>(std::llround(x[1] * kBeat)), static_cast<Ticks>(std::llround(x[2] * kBeat)),
                                         static_cast<int32_t>(x[0]) - 60, 0, static_cast<float>(x[3])));
    REQUIRE(store.dispatch(AddClip{track, playback_fixture::clip(ids, 0, 32 * kBeat, n, "Drums")}).ok());
  }
  std::vector<std::vector<float>> render(double seconds, bool jit = false, bool cones = true) const {
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = jit;
    c.voiceCones = cones;
    c.sampleRate = kRate;
    auto l = app::ProjectLink::create(c, store.current());
    REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
    app::ProjectLink& link = **l;
    REQUIRE(link.waitForSamples(30.0));
    if (jit) REQUIRE(link.waitForJit(180.0));
    link.flush();
    engine::BufferSink sink;
    auto st = link.renderOffline(0, static_cast<uint64_t>(std::llround(seconds * kRate)), sink);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    CHECK(link.lastError().empty());
    if (jit) {  // (BR.AG: a compile the JIT refuses leaves the unit interpreted, which would match the interpreter)
      const app::JitStats js = link.jitStats();
      CHECK(js.errors == 0);
      CHECK(js.refineErrors == 0);
      CHECK(js.published >= 1);
    }
    CHECK(link.stats().typeCutWires == 0);  // (a wire the compiler refused is cut: every pad would answer every key)
    REQUIRE(sink.channels.size() == 2);
    return sink.channels;
  }
};

}  // namespace

TEST_CASE("DR.1 Drum Sampler: a note's key plays its pad's sample (recorded pitch, to its end), no other pad's; velocity; "
          "the chain's Volume and Pan; JIT == interpreter") {
  Kit k("pq_dr1_pads");
  k.load(0, sine(300.0, 0.5, 0.4));
  k.load(1, sine(600.0, 0.5, 0.4));
  k.load(5, sine(900.0, 0.5, 0.4));
  // Pad 0 (key 36) at 0 s, a short note; pad 1 (key 37) at 1 s; a key no pad has (60) at 2 s; pad 5 (key 41) at 3 s at
  // velocity 127, then at 4 s at half of it; pad 0 again at 5 s.
  k.notes({{36, 0, 0.1, 127}, {37, 2, 1, 127}, {60, 4, 1, 127}, {41, 6, 0.5, 127}, {41, 8, 0.5, 63.5}, {36, 10, 0.5, 127}});
  const auto o = k.render(6.0);
  {
    const auto oj = k.render(6.0, true);
    double worst = 0.0;
    for (int c = 0; c < 2; ++c)
      for (size_t i = 0; i < o[c].size(); ++i) worst = std::max(worst, std::fabs(static_cast<double>(o[c][i]) - oj[c][i]));
    CHECK(worst < 1e-6);
  }
  // Each pad's own sample, at its recorded pitch (the notes are C1 … F1: 65 … 87 Hz), to its end (0.4 s) though the
  // first note lasts 50 ms.
  CHECK(hzBetween(o[0], 0.05, 0.35) == doctest::Approx(300.0).epsilon(1e-3));
  CHECK(hzBetween(o[0], 1.05, 1.35) == doctest::Approx(600.0).epsilon(1e-3));
  CHECK(hzBetween(o[0], 3.05, 3.35) == doctest::Approx(900.0).epsilon(1e-3));
  CHECK(rms(o[0], 0.05, 0.35) > 0.2);
  CHECK(rms(o[0], 0.45, 0.95) < 1e-6);  // the sample ended, nothing else sounded
  CHECK(rms(o[0], 1.45, 1.95) < 1e-6);
  CHECK(rms(o[0], 2.0, 2.95) < 1e-6);   // key 60: no pad
  // At velocity 127 the pad plays the sample as it is (0.5 peak: rms 0.354), centred: both channels alike.
  CHECK(rms(o[0], 0.05, 0.35) == doctest::Approx(0.5 / std::numbers::sqrt2).epsilon(0.01));
  CHECK(rms(o[1], 0.05, 0.35) == doctest::Approx(rms(o[0], 0.05, 0.35)).epsilon(1e-4));
  // Velocity → level: (v / 127) ^ 1.4.
  CHECK(rms(o[0], 4.05, 4.35) / rms(o[0], 3.05, 3.35) == doctest::Approx(std::pow(0.5, kPadVelocityCurve)).epsilon(0.01));
  // The pad's chain mixer: Volume −6 dB, Pan hard left.
  {
    const DrumPad p = k.pad(0);
    k.run(ops::setChainMixer(*k.store.current(), p.chain, -6.0f, -1.0f));
    const auto m = k.render(1.0);
    CHECK(rms(m[0], 0.05, 0.35) == doctest::Approx(rms(o[0], 0.05, 0.35) * std::pow(10.0, -6.0 / 20.0)).epsilon(0.01));
    CHECK(rms(m[1], 0.05, 0.35) < 1e-4);
  }
}

TEST_CASE("DR.1 Drum Sampler: a pad's voice ends with its sample (a 1-voice kit without stealing)") {
  Kit k("pq_dr1_voices");
  k.load(0, sine(300.0, 0.5, 0.3));
  k.load(1, sine(600.0, 0.5, 0.3));
  k.run(ops::setDeviceSetting(*k.store.current(), k.drums, std::string(kGroupVoices), 1.0));
  k.run(ops::setDeviceSetting(*k.store.current(), k.drums, std::string(kGroupSteal), 2.0));  // None: a note beyond is dropped
  // Pad 0 at 0 s (0.3 s of sample); pad 1 at 0.1 s — the one voice is busy: dropped; pad 1 again at 1 s: the first
  // voice has ended (the sample's end + the 20 ms release), so it plays.
  k.notes({{36, 0, 0.1, 127}, {37, 0.2, 0.1, 127}, {37, 2, 0.1, 127}});
  const auto o = k.render(1.5);
  CHECK(hzBetween(o[0], 0.12, 0.28) == doctest::Approx(300.0).epsilon(1e-3));  // pad 0 alone
  CHECK(rms(o[0], 0.45, 0.95) < 1e-6);
  CHECK(rms(o[0], 1.05, 1.25) > 0.2);
  CHECK(hzBetween(o[0], 1.05, 1.25) == doctest::Approx(600.0).epsilon(1e-3));
}

TEST_CASE("DR.1 Drum Sampler choke: a closed-hat note cuts the open hat at its frame over 3 ms; unchoked it rings on") {
  Kit k("pq_dr1_choke");
  k.load(2, std::vector<float>(at(0.1), 0.0f));  // the closed hat: a silent sample (so what is heard is the open hat)
  k.load(3, sine(500.0, 0.5, 1.5));              // the open hat: 1.5 s
  k.run(ops::setDrumRole(*k.store.current(), k.pad(2).chain, DrumRole::Hat));
  k.run(ops::setDrumRole(*k.store.current(), k.pad(3).chain, DrumRole::OpenHat));
  CHECK(k.pad(2).choke == kHatChokeGroup);
  CHECK(k.pad(3).choke == kHatChokeGroup);
  // Open at 0 s; closed at 0.5 s (frame 24000).
  k.notes({{39, 0, 0.2, 127}, {38, 1, 0.2, 127}});
  const auto choked = k.render(1.6);
  const size_t cut = at(0.5), fade = at(0.003);
  CHECK(rms(choked[0], 0.1, 0.45) > 0.3);
  double after = 0.0;
  for (size_t i = cut + fade + 2; i < choked[0].size(); ++i) after = std::max(after, std::fabs(static_cast<double>(choked[0][i])));
  CHECK(after < 1e-5);  // gone 3 ms after the closed hat's frame
  // Inside the fade it still sounds (a fade, not a click to zero).
  {
    double mid = 0.0;
    for (size_t i = cut; i < cut + fade / 2; ++i) mid = std::max(mid, std::fabs(static_cast<double>(choked[0][i])));
    CHECK(mid > 0.05);
  }
  // Without the choke group the open hat rings on, and up to the closed hat's frame the two renders are the same
  // samples: the cut starts exactly there.
  k.run(ops::setDrumChoke(*k.store.current(), k.pad(2).chain, 0));
  k.run(ops::setDrumChoke(*k.store.current(), k.pad(3).chain, 0));
  const auto open = k.render(1.6);
  CHECK(rms(open[0], 0.6, 1.4) > 0.3);
  double before = 0.0;
  for (size_t i = 0; i < cut; ++i) before = std::max(before, std::fabs(static_cast<double>(open[0][i]) - choked[0][i]));
  CHECK(before == 0.0);
  // The open hat chokes itself too (one hat at a time): a second open hat at 0.5 s restarts it, the first one's phase
  // gone within the fade.
  {
    Kit self("pq_dr1_choke_self");
    self.load(3, sine(500.0, 0.5, 1.5));
    self.run(ops::setDrumChoke(*self.store.current(), self.pad(3).chain, 2));
    self.notes({{39, 0, 0.2, 127}, {39, 1.01, 0.2, 127}});  // (off the sample's period: the phases differ)
    const auto s = self.render(1.2);
    // One voice's level after the fade (two overlapping would read up to twice it).
    CHECK(rms(s[0], 0.6, 1.1) == doctest::Approx(0.5 / std::numbers::sqrt2).epsilon(0.02));
  }
}

TEST_CASE("DQ.1a Drum Sampler voice cones: a busy 16-pad pattern renders as without them (interpreter, JIT)") {
  Kit k("pq_dq1a_cones");
  // 16 pads, sample lengths 0.05 … 0.8 s (tails overlap the next notes), each its own pitch.
  for (uint32_t p = 0; p < 16; ++p) k.load(p, sine(200.0 + 37.0 * p, 0.3, 0.05 + 0.05 * p));
  // Sixteenth notes over 4 beats cycling through the pads in a scrambled order, chords of two now and then, short and
  // long notes: up to ~10 voices at once (two groups), lanes freed and reused.
  std::vector<std::array<double, 4>> ns;
  for (int i = 0; i < 64; ++i) {
    const int pad = (i * 7 + i / 5) % 16;
    ns.push_back({36.0 + pad, 0.25 * i, (i % 3 == 0) ? 0.6 : 0.1, 40.0 + (i * 13) % 88});
    if (i % 4 == 1) ns.push_back({36.0 + (pad + 5) % 16, 0.25 * i, 0.2, 100.0});
  }
  k.notes(ns);
  auto worst = [](const std::vector<std::vector<float>>& a, const std::vector<std::vector<float>>& b) {
    double w = 0.0;
    for (int c = 0; c < 2; ++c)
      for (size_t i = 0; i < a[c].size(); ++i) w = std::max(w, std::fabs(static_cast<double>(a[c][i]) - b[c][i]));
    return w;
  };
  const auto ref = k.render(9.0, false, false);
  CHECK(rms(ref[0], 0.0, 8.0) > 0.05);
  const auto on = k.render(9.0, false, true);
  CHECK(worst(ref, on) < 1e-6);
  const auto jitOn = k.render(9.0, true, true);
  CHECK(worst(ref, jitOn) < 1e-5);
  const auto jitOff = k.render(9.0, true, false);
  CHECK(worst(jitOff, jitOn) < 1e-6);
}

// BR.AG (ticket 2026-12-14_09-02-41): a pad's Pitch Envelope switched on (Amount 0: a structural change only) gives its
// voice cone a per-sample loop, so a chain; the JIT's chain edges (joinEdges) took ops of the regions around it from
// another cone (other pads, shared code), skipped while the envelope's pad slept: pads that did play went silent or
// wrong. Pads 0, 1 and 5 play; the envelope on each of the 16 pads in turn: the JIT with its cones renders as the
// interpreter and as the JIT without cones.
TEST_CASE("BR.AG Drum Sampler: a Pitch Envelope on any one pad leaves the other pads' render alone (JIT cones == "
          "interpreter == JIT without cones)" * doctest::test_suite("slow")) {
  Kit k("pq_brag_cones");
  k.load(0, sine(300.0, 0.5, 0.3));
  k.load(1, sine(600.0, 0.5, 0.3));
  k.load(5, sine(900.0, 0.5, 0.3));
  k.notes({{36, 0, 0.1, 127}, {37, 0.5, 0.2, 100}, {41, 1, 0.5, 127}, {36, 1.5, 0.1, 80}, {37, 1.75, 0.1, 127}, {41, 2, 0.1, 64}});
  auto worst = [](const std::vector<std::vector<float>>& a, const std::vector<std::vector<float>>& b) {
    double w = 0.0;
    for (int c = 0; c < 2; ++c)
      for (size_t i = 0; i < a[c].size(); ++i) w = std::max(w, std::fabs(static_cast<double>(a[c][i]) - b[c][i]));
    return w;
  };
  auto pitchEnvOf = [&](uint32_t pad) {
    const DeviceId group = k.pad(pad).sampler;
    DeviceId env;
    forEachDevice(*k.store.current(), [&](const Device& d, const Track&) {
      if (d.group == group && d.name == "Pitch Envelope") env = d.id;
    });
    REQUIRE(env.valid());
    return env;
  };
  const auto ref = k.render(1.8);
  CHECK(rms(ref[0], 0.0, 1.8) > 0.05);
  for (uint32_t p = 0; p < 16; ++p) {
    CAPTURE(p);
    const DeviceId env[] = {pitchEnvOf(p)};
    k.run(ops::setDevicesActive(*k.store.current(), env, true));
    const auto interp = k.render(1.8);
    const auto jitOn = k.render(1.8, true, true);
    const auto jitOff = k.render(1.8, true, false);
    CHECK(worst(ref, interp) < 1e-6);
    CHECK(worst(interp, jitOn) < 1e-6);
    CHECK(worst(jitOff, jitOn) < 1e-6);
    k.run(ops::setDevicesActive(*k.store.current(), env, false));
  }
}

// BR.AP (ticket 2026-12-15_17-40-21): a click on a pad auditions that pad alone. The ticket's kit had a Drum Sequencer
// in front of it: the audition entered the note stages, the sequencer took it as its gate and played its pattern (every
// tagged pad at once). ProjectLink::auditionKey (what the face's pad click calls, tests/views/test_drum_sampler_face.cpp)
// goes past the note stages: only the clicked pad's sample sounds, at its recorded pitch; interpreter and JIT.
TEST_CASE("BR.AP Drum Sampler: a pad audition (ProjectLink::auditionKey) plays only that pad, past a Drum Sequencer") {
  Kit k("pq_brap_audition");
  k.load(0, sine(300.0, 0.5, 0.4));
  k.load(1, sine(600.0, 0.5, 0.4));
  k.load(2, sine(750.0, 0.5, 0.4));
  k.load(5, sine(900.0, 0.5, 0.4));
  k.run(ops::setDrumRole(*k.store.current(), k.pad(0).chain, DrumRole::Kick));
  k.run(ops::setDrumRole(*k.store.current(), k.pad(1).chain, DrumRole::Snare));
  k.run(ops::setDrumRole(*k.store.current(), k.pad(2).chain, DrumRole::Hat));
  k.run(ops::setDrumRole(*k.store.current(), k.pad(5).chain, DrumRole::Tom));
  for (const bool seq : {false, true}) {
    if (seq)
      k.run(ops::addDevice(*k.store.current(), k.store.ids(), k.track, noteDevicePatch("drum_sequencer"), DeviceKind::AudioEffect));
    for (const bool jit : {false, true}) {
      CAPTURE(seq);
      CAPTURE(jit);
      app::LinkConfig c;
      c.compileThread = false;
      c.sleepAfterMs = 0.0f;
      c.jit = jit;
      c.sampleRate = kRate;
      auto l = app::ProjectLink::create(c, k.store.current());
      REQUIRE(l.ok());
      app::ProjectLink& link = **l;
      REQUIRE(link.waitForSamples(30.0));
      if (jit) REQUIRE(link.waitForJit(180.0));
      link.flush();
      constexpr uint32_t kBlock = 256;
      int64_t t = 0;
      for (const uint32_t pad : {1u, 5u, 0u}) {
        CAPTURE(pad);
        link.auditionKey(k.drums.value, k.pad(pad).key, 127.0f, 100.0f);
        std::vector<float> lch(kBlock), rch(kBlock), out;
        for (uint32_t b = 0; b < static_cast<uint32_t>(0.6 * kRate) / kBlock; ++b) {
          float* ch[2] = {lch.data(), rch.data()};
          link.engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, t});
          t += kBlock;
          out.insert(out.end(), lch.begin(), lch.end());
        }
        const double hz = pad == 0 ? 300.0 : pad == 1 ? 600.0 : 900.0;
        // The pad's sample alone, at full velocity: its own level and pitch (another pad's would add to both).
        CHECK(rms(out, 0.05, 0.3) == doctest::Approx(0.5 / std::numbers::sqrt2).epsilon(0.01));
        CHECK(hzBetween(out, 0.05, 0.3) == doctest::Approx(hz).epsilon(1e-3));
        CHECK(rms(out, 0.45, 0.58) < 1e-6);  // nothing after it (no pattern goes on)
      }
    }
  }
}
