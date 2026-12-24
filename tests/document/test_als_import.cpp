// AL.1: Ableton Live Sets (pq/document/als_import.h) — the hand-written set tests/document/fixtures/als/small_set.xml,
// read plain and gzip'd (as Live writes it), then imported into the document fixture: replacing the project (File →
// Import Ableton Set) and appended after its tracks (a drop), each one undo step. AL.3: instruments_set.xml — Simpler /
// Sampler, Drum Rack, racks + macros, PhaserNew, Delay, VST3, device automation — one case per mapping.

#include <doctest/doctest.h>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include <zlib.h>

#include "edit_helpers.h"
#include "pq/core/file_io.h"
#include "pq/document/als_import.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/devices.h"
#include "pq/document/drum_kit.h"
#include "pq/document/lower.h"
#include "pq/document/meta.h"
#include "pq/document/midi_key.h"
#include "pq/document/pitch_resolve.h"
#include "pq/document/edit_meta.h"
#include "pq/document/modules_effects.h"
#include "pq/document/modules_eq.h"
#include "pq/document/plugin_devices.h"
#include "pq/document/racks.h"
#include "pq/meta/registry.h"
#include "pq/meta/sampler.h"
#include "pq/document/samples.h"

using namespace pq::doc;
using namespace edit_test;
using doctest_fixture::Fixture;

namespace {

namespace fs = std::filesystem;
constexpr pq::Ticks kQ = pq::kPpq;

std::vector<uint8_t> readBytes(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

std::vector<uint8_t> gzip(const std::vector<uint8_t>& in) {
  z_stream z{};
  REQUIRE(deflateInit2(&z, Z_BEST_SPEED, Z_DEFLATED, 16 + MAX_WBITS, 8, Z_DEFAULT_STRATEGY) == Z_OK);
  std::vector<uint8_t> out(deflateBound(&z, static_cast<uLong>(in.size())) + 64);
  z.next_in = const_cast<Bytef*>(in.data());
  z.avail_in = static_cast<uInt>(in.size());
  z.next_out = out.data();
  z.avail_out = static_cast<uInt>(out.size());
  REQUIRE(deflate(&z, Z_FINISH) == Z_STREAM_END);
  out.resize(z.total_out);
  deflateEnd(&z);
  return out;
}

void writeWav(const fs::path& p, uint32_t frames, uint32_t rate) {
  fs::create_directories(p.parent_path());
  std::ofstream f(p, std::ios::binary);
  auto u32 = [&](uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
  auto u16 = [&](uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
  const uint32_t bytes = frames * 2;
  f.write("RIFF", 4);
  u32(36 + bytes);
  f.write("WAVEfmt ", 8);
  u32(16);
  u16(1);
  u16(1);
  u32(rate);
  u32(rate * 2);
  u16(2);
  u16(16);
  f.write("data", 4);
  u32(bytes);
  std::mt19937 rng(7);
  for (uint32_t i = 0; i < frames; ++i) u16(static_cast<uint16_t>(rng()));
}

pq::Result<SampleProbe> probeWav(std::string_view path) {
  const std::vector<uint8_t> d = readBytes(pq::pathFromUtf8(std::string(path)));
  if (d.size() < 44 || std::memcmp(d.data(), "RIFF", 4) != 0) return pq::Error{pq::ErrorCode::Parse, "not a WAV", {}};
  uint16_t ch = 0;
  uint32_t rate = 0, bytes = 0;
  std::memcpy(&ch, d.data() + 22, 2);
  std::memcpy(&rate, d.data() + 24, 4);
  std::memcpy(&bytes, d.data() + 40, 4);
  return SampleProbe{static_cast<int64_t>(bytes / (2u * ch)), static_cast<double>(rate), ch};
}

fs::path fixture() { return fs::path(std::string(PQ_TEST_DATA_DIR)) / "document" / "fixtures" / "als" / "small_set.xml"; }

const Track* named(const Project& p, std::string_view name) {
  const Track* found = nullptr;
  forEachTrack(p, [&](const Track& t, const Track*) {
    if (!found && t.name == name) found = &t;
  });
  return found;
}

}  // namespace

TEST_CASE("als: the set read plain and gzip'd alike — tracks, mixer, clips, notes, timing, session clips, devices") {
  const std::vector<uint8_t> plain = readBytes(fixture());
  REQUIRE_FALSE(plain.empty());
  auto a = parseAls(plain);
  REQUIRE_MESSAGE(a.ok(), (a.ok() ? "" : a.error().message));
  auto z = parseAls(gzip(plain));
  REQUIRE(z.ok());
  CHECK(z->tracks.size() == a->tracks.size());
  CHECK(z->creator == "Ableton Live 11.3.13");
  const AlsSet& s = *a;
  REQUIRE(s.tracks.size() == 4);
  CHECK(s.tracks[0].kind == AlsTrack::Kind::Group);
  CHECK(s.tracks[1].kind == AlsTrack::Kind::Midi);
  CHECK(s.tracks[1].groupId == 10);
  CHECK(s.tracks[2].name == "Tone Track");  // the user's name over the effective one
  CHECK(s.tracks[3].kind == AlsTrack::Kind::Return);
  const AlsTrack& keys = s.tracks[1];
  CHECK_FALSE(keys.on);
  CHECK(keys.solo);
  CHECK(keys.volume == doctest::Approx(0.5));
  CHECK(keys.sends == std::vector<double>{0.5});
  CHECK(keys.volumeEnv.size() == 2);  // Live's default event is not a point
  CHECK(keys.otherEnvelopes == 1);
  CHECK(keys.sessionClips == 1);
  {
    std::vector<std::string> names;
    for (const AlsDevice& d : keys.devices) names.push_back(d.name);
    CHECK(names == std::vector<std::string>{"Operator", "Eq8", "Eq8"});
    CHECK(keys.devices[1].on);
    CHECK_FALSE(keys.devices[2].on);
    CHECK(keys.devices[1].param("Bands.1/ParameterA/Freq", 0.0) == 500.0);
    CHECK(keys.devices[1].param("GlobalGain", 0.0) == -2.0);
  }
  REQUIRE(keys.clips.size() == 1);
  CHECK(keys.clips[0].notes.size() == 3);
  CHECK(s.tracks[2].clips.size() == 2);
  CHECK(s.tempo == doctest::Approx(128.0));
  CHECK(s.tempoEnv.size() == 2);
  REQUIRE(s.signatures.size() == 2);
  CHECK(s.signatures[1].value == doctest::Approx(200.0));
  REQUIRE(s.locators.size() == 1);
  CHECK(s.locators[0].name == "Verse");
  CHECK(s.loopOn);
  CHECK_FALSE(parseAls(std::vector<uint8_t>{'<', 'x', '/', '>'}).ok());  // XML, not a Live Set
  std::vector<uint8_t> cut = gzip(plain);
  cut.resize(cut.size() / 2);
  CHECK_FALSE(parseAls(cut).ok());  // a damaged stream
}

// AQ.21 (audit document-10): a jump in Live is two events at one time; the earlier one was dropped, and the flat stretch before
// the next change became a ramp: 32 beats lasted 14.8 s instead of 13.7, and everything after them was late.
TEST_CASE("als (AQ.21): tempo jumps stay jumps, ramps ramps; an unwarped clip lasts what it does at the tempo where it lies") {
  using Env = std::vector<AlsPoint>;
  Fixture f;
  const fs::path dir = fs::temp_directory_path() / "pq_doc_als_tempo";
  std::error_code ec;
  fs::remove_all(dir, ec);
  for (const char* sample : {"tone.wav", "gone.wav"})  // (the unwarped clip's is the second)
    writeWav(dir / "Samples" / "Imported" / sample, 48000, 48000);
  auto set = parseAls(readBytes(fixture()));
  REQUIRE(set.ok());
  ops::AlsImportOptions opt;
  opt.replaceProject = true;
  opt.alsDir = pq::utf8Of(dir);
  opt.probe = probeWav;
  auto import = [&](Env env) {
    set->tempoEnv = std::move(env);
    ops::AlsImportReport rep;
    auto e = ops::importAls(f.doc(), f.store.ids(), *set, opt, &rep);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? "" : e.error().message));
    commit(f.store, e);
    return f.doc().timeline->tempo;
  };
  const auto jumps = import({{8, 128}, {8, 140}, {48, 140}, {48, 120}});
  REQUIRE(jumps.size() == 3);
  CHECK(jumps[0].bpm == 128.0);
  CHECK(jumps[1].tick == 8 * kQ);
  CHECK(jumps[1].bpm == 140.0);
  CHECK(jumps[2].tick == 48 * kQ);
  CHECK(jumps[2].bpm == 120.0);
  for (const pq::TempoPoint& t : jumps) CHECK(t.curve == pq::TempoCurve::Step);
  const pq::TempoMap& map = f.doc().timeline->tempoMap;
  CHECK(map.ticksToSeconds(48 * kQ) - map.ticksToSeconds(8 * kQ) == doctest::Approx(40.0 * 60.0 / 140.0));
  // The unwarped clip, beats 12 to 16, after the first jump: four beats at 140, not at the set's manual 128.
  const Track* tone = named(f.doc(), "Tone Track");
  REQUIRE(tone != nullptr);
  REQUIRE(tone->clips.size() == 2);
  const AudioClip& free = *tone->clips[1].audio;
  REQUIRE(free.warp == AudioWarp::Off);
  CHECK(free.start == 12 * kQ);
  CHECK(free.seconds == doctest::Approx(4.0 * 60.0 / 140.0));
  // A ramp that ends in a jump: up to 140 over 16 beats, then 100.
  const auto ramp = import({{0, 120}, {16, 140}, {16, 100}});
  REQUIRE(ramp.size() == 3);
  CHECK(ramp[0].bpm == 120.0);
  CHECK(ramp[0].curve == pq::TempoCurve::Linear);
  CHECK(ramp[1].tick == 16 * kQ - 1);
  CHECK(ramp[1].bpm == 140.0);
  CHECK(ramp[2].tick == 16 * kQ);
  CHECK(ramp[2].bpm == 100.0);
}

TEST_CASE("als: imported as the project (one undo step) — groups nest, mixer and sends, MIDI clips with Live's note "
          "properties, an audio clip with its warp, tempo / signatures / locators / loop, the report") {
  Fixture f;
  const fs::path dir = fs::temp_directory_path() / "pq_doc_als_import";
  std::error_code ec;
  fs::remove_all(dir, ec);
  writeWav(dir / "Samples" / "Imported" / "tone.wav", 48000, 48000);
  auto set = parseAls(readBytes(fixture()));
  REQUIRE(set.ok());
  ops::AlsImportOptions opt;
  opt.replaceProject = true;
  opt.alsDir = pq::utf8Of(dir);
  opt.probe = probeWav;
  ops::AlsImportReport rep;
  auto e = ops::importAls(f.doc(), f.store.ids(), *set, opt, &rep);
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? "" : e.error().message));
  commit(f.store, e);
  const Project& p = f.doc();
  // Tracks: Band (a group holding Keys), Tone Track; the returns: A-Verb only (the project's went).
  REQUIRE(p.tracks.size() == 2);
  CHECK(p.tracks[0]->name == "Band");
  CHECK(p.tracks[0]->kind == TrackKind::Group);
  REQUIRE(p.tracks[0]->children.size() == 1);
  CHECK(p.tracks[0]->children[0]->name == "Keys");
  CHECK(p.tracks[1]->name == "Tone Track");
  REQUIRE(p.returns.size() == 1);
  CHECK(p.returns[0]->name == "A-Verb");
  CHECK(p.tracks[0]->colour == alsColour(16));
  // Mixer.
  const Track& keys = *named(p, "Keys");
  CHECK(keys.mixer.mute);
  CHECK(keys.mixer.solo);
  CHECK(keys.mixer.volumeDb == doctest::Approx(-6.0206).epsilon(1e-3));
  CHECK(keys.mixer.pan == doctest::Approx(-0.25));
  REQUIRE(keys.mixer.sends.size() == 1);
  CHECK(keys.mixer.sends[0].target == p.returns[0]->id);
  CHECK(keys.mixer.sends[0].levelDb == doctest::Approx(-6.0206).epsilon(1e-3));
  REQUIRE(keys.lanes.size() == 1);
  CHECK(keys.lanes[0]->points.size() == 2);
  CHECK(keys.lanes[0]->points[1].tick == 8 * kQ);
  CHECK(keys.lanes[0]->points[1].value == doctest::Approx(-6.0206).epsilon(1e-3));
  CHECK(p.master->mixer.volumeDb == doctest::Approx(-3.0).epsilon(1e-3));
  // The MIDI clip: placed, its start marker and loop, the notes' properties.
  REQUIRE(keys.clips.size() == 1);
  const NoteClip& c = *keys.clips[0].clip;
  CHECK(c.start == 4 * kQ);
  CHECK(c.length == 8 * kQ);
  CHECK(c.contentStart == kQ);
  CHECK(c.loop.enabled);
  CHECK(c.loop.end == 4 * kQ);
  CHECK(c.name == "Chords");
  std::vector<Note> notes(c.notes.begin(), c.notes.end());
  REQUIRE(notes.size() == 3);
  const Note& n60 = notes[0].velocity == 100.0f ? notes[0] : notes[1];
  CHECK(n60.chance == doctest::Approx(0.5f));
  CHECK(n60.releaseVelocity == doctest::Approx(70.0f));
  CHECK(n60.velocityRange == doctest::Approx(10.0f));
  const Note& off = notes[2];
  CHECK(off.start == 2 * kQ);
  CHECK_FALSE(off.enabled());
  REQUIRE(notes[0].pitch.kind() == pq::tuning::PitchKind::Degree);
  const Note& n64 = notes[0].velocity == 90.0f ? notes[0] : notes[1];
  auto abs = [](const Note& n) { return n.pitch.equave() * 12 + n.pitch.degree(); };
  CHECK(abs(n64) - abs(n60) == 4);  // a major third in the 12-EDO default tuning
  // The audio clip: its sample from the set's Samples folder, Complex, markers, gain, transpose, fades.
  const Track& tone = *named(p, "Tone Track");
  REQUIRE(tone.clips.size() == 1);
  const AudioClip& a = *tone.clips[0].audio;
  CHECK(a.start == 8 * kQ);
  CHECK(a.warp == AudioWarp::Complex);
  REQUIRE(a.markers.size() == 2);
  CHECK(a.markers[1].sourceFrame == doctest::Approx(48000.0));
  CHECK(a.markers[1].content == 2 * kQ);
  CHECK(a.sourceBpm == doctest::Approx(120.0));
  CHECK(a.gainDb == doctest::Approx(-6.0206).epsilon(1e-3));
  CHECK(a.transpose.cents == doctest::Approx(-1200.0));
  CHECK(a.detuneCents == doctest::Approx(25.0f));
  CHECK(a.fadeIn.length == kQ / 4);
  REQUIRE(findSample(p, a.sample) != nullptr);
  // Timing.
  const auto& tempo = p.timeline->tempo;
  REQUIRE(tempo.size() == 2);
  CHECK(tempo[0].bpm == doctest::Approx(128.0));
  CHECK(tempo[1].tick == 16 * kQ);
  CHECK(tempo[1].bpm == doctest::Approx(140.0));
  CHECK(p.timeline->sigMap.changeCount() == 2);
  CHECK(p.timeline->sigMap.changeStartTick(1) == 8 * kQ);  // bar 3 of 4/4
  CHECK(p.timeline->sigMap.changeSignature(1) == pq::TimeSignature{3, 4});
  REQUIRE(p.locators != nullptr);
  REQUIRE(p.locators->size() == 1);
  CHECK((*p.locators)[0].tick == 8 * kQ);
  CHECK(p.loop.enabled);
  CHECK(p.loop.start == 4 * kQ);
  CHECK(p.loop.end == 12 * kQ);
  // The report.
  CHECK(rep.tracks == 3);
  CHECK(rep.returns == 1);
  CHECK(rep.midiClips == 1);
  CHECK(rep.audioClips == 1);
  CHECK(rep.notes == 3);
  CHECK(rep.sessionClips == 1);
  CHECK(rep.skippedAutomation == 1);
  REQUIRE(rep.missingSamples.size() == 1);
  CHECK(rep.missingSamples[0].find("gone.wav") != std::string::npos);
  // AL.2: the two EQ Eights, the return's Reverb and the master's Limiter as ours; the Operator listed.
  CHECK(rep.devices == 4);
  CHECK(rep.skippedDevices == std::vector<std::string>{"Operator"});
  CHECK(rep.lines().size() >= 4);
  // What the devices became — the modules on the tracks' paths in order, the parameters in our units.
  std::vector<const Device*> eqs;
  for (const DevicePtr& d : keys.devices)
    if (!d->group.valid() && d->name == "EQ") eqs.push_back(d.get());
  REQUIRE(eqs.size() == 2);
  CHECK(eqs[0]->active);
  CHECK_FALSE(eqs[1]->active);
  // The set's Operator is not ours: no instrument in its place (not a new track's own either), and the report says whose it was.
  for (const DevicePtr& d : keys.devices)
    if (!d->group.valid()) CHECK(d->name == "EQ");
  CHECK(rep.missingInstruments == std::vector<std::string>{"Keys (Operator)"});
  bool said = false;
  for (const std::string& l : rep.lines()) said = said || (l.find("Silent") != std::string::npos && l.find("Keys (Operator)") != std::string::npos);
  CHECK(said);
  // Three bands on (the third was off in Live): HP 12 dB at 80 Hz, a bell at 500 Hz +3 dB Q 2, LP 48 dB at 12 kHz.
  std::vector<const Device*> bands;
  for (const DevicePtr& d : keys.devices)
    if (d->name.rfind("Band", 0) == 0 && isGroupDevice(*d) && groupContains(keys.devices, eqs[0]->id, d->id)) bands.push_back(d.get());
  REQUIRE(bands.size() == 3);
  const std::optional<EqInfo> eq = eqInfo(p, eqs[0]->id);
  REQUIRE(eq.has_value());
  CHECK(eq->bands[0].size() == 3);  // chain A: the one a Stereo EQ plays
  CHECK(eq->bands[1].empty());
  CHECK(valueBlockUnits(*findDevice(p, eq->mode).device) == 0.0);
  auto units = [&](const std::vector<DevicePtr>& list, DeviceId in, std::string_view name) {
    for (const DevicePtr& d : list)
      if (d->name == name && groupContains(list, in, d->id)) return valueBlockUnits(*d);
    FAIL_CHECK("no " << std::string(name));
    return 0.0;
  };
  CHECK(units(keys.devices, bands[0]->id, "Type") == doctest::Approx(1.0));
  CHECK(units(keys.devices, bands[0]->id, "Frequency") == doctest::Approx(80.0).epsilon(1e-3));
  CHECK(units(keys.devices, bands[1]->id, "Type") == doctest::Approx(4.0));
  CHECK(units(keys.devices, bands[1]->id, "Frequency") == doctest::Approx(500.0).epsilon(1e-3));
  CHECK(units(keys.devices, bands[1]->id, "Gain") == doctest::Approx(3.0).epsilon(1e-3));
  CHECK(units(keys.devices, bands[1]->id, "Q") == doctest::Approx(2.0).epsilon(1e-3));
  CHECK(units(keys.devices, bands[2]->id, "Type") == doctest::Approx(0.0));
  CHECK(units(keys.devices, bands[2]->id, "Stages") == doctest::Approx(4.0));
  CHECK(units(keys.devices, eqs[0]->id, "Output") == doctest::Approx(-2.0).epsilon(1e-3));
  // The master's Limiter.
  REQUIRE(p.master != nullptr);
  const Device* lim = nullptr;
  for (const DevicePtr& d : p.master->devices)
    if (!d->group.valid() && d->name == "Limiter") lim = d.get();
  REQUIRE(lim != nullptr);
  CHECK(units(p.master->devices, lim->id, "Ceiling") == doctest::Approx(-1.0).epsilon(1e-3));
  CHECK(units(p.master->devices, lim->id, "Lookahead") == doctest::Approx(0.006).epsilon(1e-3));
  CHECK(units(p.master->devices, lim->id, "Release") == doctest::Approx(0.1).epsilon(1e-3));
}

// AL.2: every mapped device lands as its module with the converted parameters (an audio track of one each, in order).
TEST_CASE("als: devices — Utility, Compressor (linear threshold → dB), Glue (its enums), Saturator, Auto Filter (a pitch "
          "cutoff → Hz), Auto Pan (its Lfo record), Chorus-Ensemble, the legacy Flanger, EQ Three, Reverb; Operator listed") {
  Fixture f;
  AlsSet set;
  AlsTrack t;
  t.kind = AlsTrack::Kind::Audio;
  t.id = 1;
  t.name = "FX";
  auto dev = [](std::string name, std::map<std::string, double> params) {
    AlsDevice d;
    d.name = std::move(name);
    d.params = std::move(params);
    return d;
  };
  t.devices = {dev("StereoGain", {{"Gain", 0.5}, {"StereoWidth", 2.0}, {"Balance", -0.5}}),
               dev("Compressor2", {{"Threshold", 0.1}, {"Ratio", 3.0}, {"Attack", 5.0}, {"Release", 120.0}, {"Gain", 2.0}}),
               dev("GlueCompressor", {{"Threshold", -12.0}, {"Ratio", 1.0}, {"Attack", 3.0}, {"Release", 2.0}, {"Makeup", 1.5}}),
               dev("Saturator", {{"PreDrive", 6.0}, {"PostDrive", -3.0}, {"DryWet", 0.8}}),
               dev("AutoFilter", {{"FilterType", 1.0}, {"Cutoff", 69.0}, {"LfoAmount", 50.0}, {"Lfo/Frequency", 2.0}}),
               dev("AutoPan", {{"Lfo/LfoAmount", 0.75}, {"Lfo/Frequency", 3.0}, {"Lfo/Phase", 90.0}}),
               dev("Chorus2", {{"Mode", 1.0}, {"Amount", 0.3}, {"DryWet", 0.4}}),
               dev("Flanger", {{"DelayTime", 4.0}, {"Feedback", 0.5}, {"DryWet", 0.6}}),
               dev("FilterEQ3", {{"GainLo", 0.5}, {"HighOn", 0.0}, {"FreqLo", 300.0}}),
               dev("Reverb", {{"DecayTime", 3000.0}, {"PreDelay", 20.0}}),
               dev("Operator", {})};
  set.tracks.push_back(t);
  ops::AlsImportOptions opt;
  opt.replaceProject = true;
  ops::AlsImportReport rep;
  auto e = ops::importAls(f.doc(), f.store.ids(), set, opt, &rep);
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? "" : e.error().message));
  commit(f.store, e);
  CHECK(rep.devices == 10);
  CHECK(rep.skippedDevices == std::vector<std::string>{"Operator"});
  const Track& fx = *named(f.doc(), "FX");
  std::vector<const Device*> mods;
  for (const DevicePtr& d : fx.devices)
    if (!d->group.valid()) mods.push_back(d.get());
  std::vector<std::string> names;
  for (const Device* d : mods) names.push_back(d->name);
  CHECK(names == std::vector<std::string>{"Utility", "Compressor", "Compressor", "Saturator", "Auto Filter", "Auto Pan",
                                          "Chorus-Ensemble", "Phaser-Flanger", "EQ Three", "Reverb"});
  REQUIRE(mods.size() == 10);
  auto u = [&](size_t i, std::string_view name) {  // the shallowest value block `name` of module i
    const DeviceId root = mods[i]->id;
    std::vector<DeviceId> level{root};
    for (int depth = 0; depth < 8 && !level.empty(); ++depth) {
      std::vector<DeviceId> next;
      for (const DevicePtr& d : fx.devices)
        if (std::find(level.begin(), level.end(), d->group) != level.end()) {
          if (d->name == name && isValueDevice(*d)) return valueBlockUnits(*d);
          if (isGroupDevice(*d)) next.push_back(d->id);
        }
      level = std::move(next);
    }
    FAIL_CHECK("no " << std::string(name));
    return 0.0;
  };
  CHECK(u(0, "Gain") == doctest::Approx(-6.0206).epsilon(1e-3));
  CHECK(u(0, "Width") == doctest::Approx(2.0).epsilon(1e-3));
  CHECK(u(0, "Balance") == doctest::Approx(-0.5).epsilon(1e-3));
  CHECK(u(1, "Threshold") == doctest::Approx(-20.0).epsilon(1e-3));
  CHECK(u(1, "Ratio") == doctest::Approx(3.0).epsilon(1e-3));
  CHECK(u(1, "Attack") == doctest::Approx(0.005).epsilon(1e-3));
  CHECK(u(1, "Release") == doctest::Approx(0.12).epsilon(1e-3));
  CHECK(u(1, "Makeup") == doctest::Approx(2.0).epsilon(1e-3));
  CHECK(u(2, "Threshold") == doctest::Approx(-12.0).epsilon(1e-3));
  CHECK(u(2, "Ratio") == doctest::Approx(4.0).epsilon(1e-3));
  CHECK(u(2, "Attack") == doctest::Approx(0.001).epsilon(1e-3));
  CHECK(u(2, "Release") == doctest::Approx(0.4).epsilon(1e-3));
  CHECK(u(3, "Drive") == doctest::Approx(6.0).epsilon(1e-3));
  CHECK(u(3, "Output") == doctest::Approx(-3.0).epsilon(1e-3));
  CHECK(u(3, "Mix") == doctest::Approx(0.8).epsilon(1e-3));
  CHECK(u(4, "Type") == doctest::Approx(1.0));
  CHECK(u(4, "Frequency") == doctest::Approx(440.0).epsilon(1e-3));
  CHECK(u(4, "LFO Amount") == doctest::Approx(0.5).epsilon(1e-3));
  CHECK(u(4, "Rate") == doctest::Approx(2.0).epsilon(1e-3));
  CHECK(u(5, "Amount") == doctest::Approx(0.75).epsilon(1e-3));
  CHECK(u(5, "Rate") == doctest::Approx(3.0).epsilon(1e-3));
  CHECK(u(5, "Stereo Phase") == doctest::Approx(0.25).epsilon(1e-3));
  CHECK(u(6, "Mode") == doctest::Approx(1.0));
  CHECK(u(6, "Amount") == doctest::Approx(0.3).epsilon(1e-3));
  CHECK(u(6, "Mix") == doctest::Approx(0.4).epsilon(1e-3));
  CHECK(u(7, "Mode") == doctest::Approx(1.0));
  CHECK(u(7, "Time") == doctest::Approx(0.004).epsilon(1e-3));
  CHECK(u(7, "Feedback") == doctest::Approx(0.5).epsilon(1e-3));
  CHECK(u(8, "Low") == doctest::Approx(-6.0206).epsilon(1e-3));
  CHECK(u(8, "Kill High") == doctest::Approx(1.0));
  CHECK(u(8, "FreqLow") == doctest::Approx(300.0).epsilon(1e-3));
  CHECK(u(9, "Decay") == doctest::Approx(3.0).epsilon(1e-3));
  CHECK(u(9, "Predelay") == doctest::Approx(0.02).epsilon(1e-3));
}

TEST_CASE("als: appended after the project's tracks (a drop) keeps the project's timing when it has clips") {
  Fixture f;
  auto set = parseAls(readBytes(fixture()));
  REQUIRE(set.ok());
  const size_t tracks0 = f.doc().tracks.size(), returns0 = f.doc().returns.size();
  const auto tempo0 = f.doc().timeline->tempo.front().bpm;
  ops::AlsImportOptions opt;  // no probe: the audio clips are reported, not imported
  ops::AlsImportReport rep;
  auto e = ops::importAls(f.doc(), f.store.ids(), *set, opt, &rep);
  REQUIRE(e.ok());
  commit(f.store, e);
  CHECK(f.doc().tracks.size() == tracks0 + 2);
  CHECK(f.doc().returns.size() == returns0 + 1);
  CHECK(f.doc().timeline->tempo.front().bpm == tempo0);
  CHECK_FALSE(rep.timingImported);
  CHECK(rep.missingSamples.size() == 2);
  REQUIRE(named(f.doc(), "Lead") != nullptr);  // the project's own tracks stay
}

TEST_CASE("als: the Samples folder is searched once (document-14)") {
  // Three clips: a sample that is not there, one found by name in a subfolder, the missing one again. Its file appears
  // while the second is probed: a second search would find it. Then the found one again: a clip without a colour of its own
  // takes its track's, also after the clip before it replaced the track.
  const fs::path dir = fs::temp_directory_path() / "pq_doc_als_one_search";
  std::error_code ec;
  fs::remove_all(dir, ec);
  writeWav(dir / "Samples" / "Deep" / "here.wav", 4800, 48000);
  AlsSet set;
  AlsTrack t;
  t.kind = AlsTrack::Kind::Audio;
  t.id = 1;
  t.name = "A";
  for (const char* n : {"gone.wav", "here.wav", "gone.wav", "here.wav"}) {
    AlsClip c;
    c.audio = true;
    c.start = 4.0 * static_cast<double>(t.clips.size()), c.end = c.start + 4.0;
    c.relativePath = std::string("Samples/Imported/") + n;
    t.clips.push_back(c);
  }
  set.tracks.push_back(t);
  Fixture f;
  ops::AlsImportOptions opt;
  opt.alsDir = pq::utf8Of(dir);
  opt.probe = [&](std::string_view path) {
    writeWav(dir / "Samples" / "Late" / "gone.wav", 4800, 48000);
    return probeWav(path);
  };
  ops::AlsImportReport rep;
  auto e = ops::importAls(f.doc(), f.store.ids(), set, opt, &rep);
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? "" : e.error().message));
  CHECK(rep.audioClips == 2);
  CHECK(rep.missingSamples == std::vector<std::string>{"Samples/Imported/gone.wav", "Samples/Imported/gone.wav"});
  commit(f.store, e);
  const Track* a = named(f.doc(), "A");
  REQUIRE(a != nullptr);
  REQUIRE(a->clips.size() == 2);
  for (const ClipSlot& c : a->clips) CHECK(c.audio->colour == a->colour);
}

TEST_CASE("als: an imported EQ keeps the controls that belong to no band (document-14)") {
  // Its panel arrives with the group, before the blocks its controls stand for: looked over after each step, the import
  // lost the Mode menu, the chain tabs and the knob.
  AlsSet set;
  AlsTrack t;
  t.kind = AlsTrack::Kind::Audio;
  t.id = 1;
  t.name = "Imported";
  AlsDevice d;
  d.name = "Eq8";
  t.devices.push_back(d);
  set.tracks.push_back(t);
  Fixture f;
  auto e = ops::importAls(f.doc(), f.store.ids(), set, ops::AlsImportOptions{});
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? "" : e.error().message));
  commit(f.store, e);
  const Track* imported = named(f.doc(), "Imported");
  REQUIRE(imported != nullptr);
  auto elements = [&](const Track& in) {
    size_t n = 0;
    for (const DevicePtr& x : in.devices)
      if (!x->group.valid() && x->name == "EQ" && x->panel) n = x->panel->elements.size();
    return n;
  };
  const size_t got = elements(*imported);
  auto byHand = ops::addDevice(f.doc(), f.store.ids(), f.doc().tracks.front()->id, std::string(kModuleItemPrefix) + "eq",
                               DeviceKind::AudioEffect, kAppend);
  REQUIRE(byHand.ok());
  commit(f.store, byHand);
  // (The import takes the default bands out, and this set's EQ has none on.)
  std::vector<DeviceId> bands;
  for (const DevicePtr& x : f.doc().tracks.front()->devices)
    if (x->name.starts_with("Band ") && groupContains(f.doc().tracks.front()->devices, byHand->devices.front(), x->id)) bands.push_back(x->id);
  for (const DeviceId b : bands) {
    auto r = ops::removeBand(f.doc(), f.store.ids(), b);
    REQUIRE(r.ok());
    commit(f.store, r);
  }
  const size_t want = elements(*f.doc().tracks.front());
  CHECK(want > 3);
  CHECK(got == want);
}

// ---- what a device becomes: chains, switches, values ---------------------------------------------------------------

namespace {

AlsDevice alsDevice(std::string name, std::map<std::string, double> params = {}, bool on = true) {
  AlsDevice d;
  d.name = std::move(name);
  d.params = std::move(params);
  d.on = on;
  return d;
}
AlsDevice alsRack(std::string name, std::vector<std::vector<AlsDevice>> chains, bool on = true) {
  AlsDevice d = alsDevice(std::move(name), {}, on);
  for (std::vector<AlsDevice>& c : chains) {
    AlsChain k;
    k.devices = std::move(c);
    d.chains.push_back(std::move(k));
  }
  return d;
}

// A set of one track "T" with these devices, imported as the project.
struct OneTrack {
  Fixture f;
  ops::AlsImportReport rep;
  explicit OneTrack(std::vector<AlsDevice> devices, AlsTrack::Kind kind = AlsTrack::Kind::Audio) {
    AlsSet set;
    AlsTrack t;
    t.kind = kind;
    t.id = 1;
    t.name = "T";
    t.devices = std::move(devices);
    set.tracks.push_back(std::move(t));
    ops::AlsImportOptions opt;
    opt.replaceProject = true;
    auto e = ops::importAls(f.doc(), f.store.ids(), set, opt, &rep);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? "" : e.error().message));
    commit(f.store, e);
    for (const std::string& n : rep.notes_) MESSAGE(n);
  }
  const Track& track() const { return *named(f.doc(), "T"); }
  std::vector<const Device*> tops() const {
    std::vector<const Device*> v;
    for (const DevicePtr& d : track().devices)
      if (!d->group.valid()) v.push_back(d.get());
    return v;
  }
  // The shallowest value block `name` in `root`.
  double units(DeviceId root, std::string_view name) const {
    std::vector<DeviceId> level{root};
    for (int depth = 0; depth < 10 && !level.empty(); ++depth) {
      std::vector<DeviceId> next;
      for (const DevicePtr& d : track().devices)
        if (std::find(level.begin(), level.end(), d->group) != level.end()) {
          if (d->name == name && isValueDevice(*d)) return valueBlockUnits(*d);
          if (isGroupDevice(*d)) next.push_back(d->id);
        }
      level = std::move(next);
    }
    FAIL_CHECK("no " << std::string(name));
    return 0.0;
  }
};

std::map<std::string, double> eqBand(int band, char side, double mode, double freq, double gain) {
  const std::string b = "Bands." + std::to_string(band) + "/Parameter" + side + "/";
  return {{b + "IsOn", 1.0}, {b + "Mode", mode}, {b + "Freq", freq}, {b + "Gain", gain}, {b + "Q", 1.0}};
}

}  // namespace

TEST_CASE("als: EQ Eight's channels — Stereo has ParameterA's bands in chain A, L/R and M/S ParameterB's in chain B too; Scale "
          "multiplies the gains") {
  for (const int mode : {0, 1, 2}) {
    CAPTURE(mode);
    std::map<std::string, double> p = eqBand(0, 'A', 3.0, 500.0, 6.0);
    p.merge(eqBand(1, 'A', 0.0, 40.0, 0.0));
    p.merge(eqBand(0, 'B', 5.0, 3000.0, -4.0));
    p["Mode"] = mode;
    p["Scale"] = 0.5;
    const OneTrack t({alsDevice("Eq8", p)});
    REQUIRE(t.tops().size() == 1);
    const std::optional<EqInfo> eq = eqInfo(t.f.doc(), t.tops()[0]->id);
    REQUIRE(eq.has_value());
    CHECK(valueBlockUnits(*findDevice(t.f.doc(), eq->mode).device) == doctest::Approx(mode));
    REQUIRE(eq->bands[0].size() == 2);
    // (a chain is sorted by frequency: the cut at 40 Hz is first)
    CHECK(t.units(eq->bands[0][1].group, "Type") == doctest::Approx(4.0));
    CHECK(t.units(eq->bands[0][1].group, "Frequency") == doctest::Approx(500.0).epsilon(1e-3));
    CHECK(t.units(eq->bands[0][1].group, "Gain") == doctest::Approx(3.0).epsilon(1e-3));
    CHECK(t.units(eq->bands[0][0].group, "Stages") == doctest::Approx(4.0));
    REQUIRE(eq->bands[1].size() == (mode == 0 ? 0u : 1u));
    if (mode == 0) continue;
    CHECK(t.units(eq->bands[1][0].group, "Type") == doctest::Approx(6.0));
    CHECK(t.units(eq->bands[1][0].group, "Frequency") == doctest::Approx(3000.0).epsilon(1e-3));
    CHECK(t.units(eq->bands[1][0].group, "Gain") == doctest::Approx(-2.0).epsilon(1e-3));
  }
}

TEST_CASE("als: Utility's old gain in dB and its channel mode, Saturator's curve, a synced LFO") {
  AlsDevice shaper = alsDevice("Saturator", {{"Type", 7.0}});
  const OneTrack t({alsDevice("StereoGain", {{"LegacyMode", 1.0}, {"LegacyGain", -15.0}, {"Gain", 1.0}, {"ChannelMode", 0.0}}),
                    alsDevice("StereoGain", {{"LegacyMode", 0.0}, {"LegacyGain", -15.0}, {"Gain", 0.5}, {"ChannelMode", 1.0}}),
                    alsDevice("Saturator", {{"Type", 5.0}}), shaper,
                    alsDevice("AutoPan", {{"Lfo/RateType", 1.0}, {"Lfo/BeatRate", 3.0}, {"Lfo/Frequency", 5.0}}),
                    alsDevice("AutoFilter", {{"Lfo/RateType", 1.0}, {"Lfo/BeatRate", 18.0}})});
  const std::vector<const Device*> d = t.tops();
  REQUIRE(d.size() == 6);
  CHECK(t.units(d[0]->id, "Gain") == doctest::Approx(-15.0).epsilon(1e-3));
  CHECK(t.units(d[0]->id, "Channel Mode") == doctest::Approx(1.0));  // Left
  CHECK(t.units(d[1]->id, "Gain") == doctest::Approx(-6.0206).epsilon(1e-3));
  CHECK(t.units(d[1]->id, "Channel Mode") == 0.0);  // Stereo
  CHECK(t.units(d[2]->id, "Type") == doctest::Approx(5.0));          // Sinoid Fold
  CHECK(t.units(d[3]->id, "Type") == 0.0);
  CHECK(std::any_of(t.rep.notes_.begin(), t.rep.notes_.end(), [](const std::string& n) { return n.find("Waveshaper") != std::string::npos; }));
  CHECK(t.units(d[4]->id, "Sync") == 1.0);
  CHECK(lfoSyncRateBeats(static_cast<size_t>(std::lround(t.units(d[4]->id, "Sync Rate")))) == doctest::Approx(1.0 / 6.0));  // 1/24
  // Three bars are not in our list: their rate in Hz at the set's 120 BPM.
  CHECK(t.units(d[5]->id, "Sync") == 0.0);
  CHECK(t.units(d[5]->id, "Rate") == doctest::Approx(2.0 / 12.0).epsilon(1e-3));
}

TEST_CASE("als: a rack that is switched off is ONE switched-off block on the path, however many chains it has; inside, its chains "
          "are as they were") {
  for (const size_t chains : {size_t{1}, size_t{2}, size_t{3}}) {
    CAPTURE(chains);
    const std::vector<std::vector<AlsDevice>> in(chains, {alsDevice("Saturator")});
    const OneTrack t({alsRack("AudioEffectGroupDevice", in, false)});
    REQUIRE(t.tops().size() == 1);
    CHECK_FALSE(t.tops()[0]->active);
    size_t found = 0;
    for (const RackInfo& r : findRacks(t.f.doc(), t.track()))
      if (r.chains.size() == chains && !r.chains[0].devices.empty() && r.chains[0].devices[0]->name == "Saturator") {
        ++found;
        for (const RackChain& c : r.chains) CHECK(c.group->active == (chains > 1));
      }
    CHECK(found == 1);
  }
}

TEST_CASE("als: a MIDI track has the instrument of the set or none, never a new track's own; what is silent is named") {
  CHECK(OneTrack({}, AlsTrack::Kind::Midi).tops().empty());
  const OneTrack sampler({alsDevice("OriginalSimpler")}, AlsTrack::Kind::Midi);
  REQUIRE(sampler.tops().size() == 1);
  CHECK(sampler.tops()[0]->name == "Sampler");
  CHECK(sampler.rep.missingInstruments.empty());
  const OneTrack effects({alsDevice("Collision"), alsDevice("StereoGain")}, AlsTrack::Kind::Midi);
  REQUIRE(effects.tops().size() == 1);
  CHECK(effects.tops()[0]->name == "Utility");
  CHECK(effects.rep.missingInstruments == std::vector<std::string>{"T (Collision)"});
  const OneTrack rack({alsRack("InstrumentGroupDevice", {{alsDevice("OriginalSimpler")}, {alsDevice("Operator")}})}, AlsTrack::Kind::Midi);
  CHECK(rack.tops().size() == 2);  // its two chains
  CHECK(rack.rep.missingInstruments == std::vector<std::string>{"T (Operator)"});
  AlsDevice vst = alsDevice("PluginDevice");
  vst.pluginFormat = "vst2";
  vst.pluginName = "Old Synth";
  vst.pluginInstrument = true;
  const OneTrack two({vst}, AlsTrack::Kind::Midi);
  CHECK(two.tops().empty());
  CHECK(two.rep.missingInstruments == std::vector<std::string>{"T (Old Synth)"});
}

// ---- the set's tuning ----------------------------------------------------------------------------------------------

namespace {

// A Live 12 set of one MIDI track "T" (in group "G") with a note of each of `keys`, a beat apart; `tuning`: its
// <TuningSystems>; `devices`: the track's.
std::vector<uint8_t> tunedSet(const std::string& tuning, const std::vector<int>& keys, const std::string& devices = "") {
  std::string x = "<?xml version=\"1.0\" encoding=\"UTF-8\"?><Ableton Creator=\"Ableton Live 12.2.7\"><LiveSet><Tracks>"
                  "<GroupTrack Id=\"1\"><Name><EffectiveName Value=\"G\" /></Name><TrackGroupId Value=\"-1\" /></GroupTrack>"
                  "<MidiTrack Id=\"2\"><Name><EffectiveName Value=\"T\" /></Name><TrackGroupId Value=\"1\" /><DeviceChain><MainSequencer>"
                  "<ClipTimeable><ArrangerAutomation><Events><MidiClip Id=\"0\" Time=\"0\"><CurrentStart Value=\"0\" /><CurrentEnd Value=\"16\" />"
                  "<Loop><LoopStart Value=\"0\" /><LoopEnd Value=\"16\" /><StartRelative Value=\"0\" /><LoopOn Value=\"false\" /></Loop>"
                  "<Notes><KeyTracks>";
  for (size_t i = 0; i < keys.size(); ++i)
    x += "<KeyTrack Id=\"" + std::to_string(i) + "\"><Notes><MidiNoteEvent Time=\"" + std::to_string(i) +
         "\" Duration=\"1\" Velocity=\"100\" /></Notes><MidiKey Value=\"" + std::to_string(keys[i]) + "\" /></KeyTrack>";
  x += "</KeyTracks></Notes></MidiClip></Events></ArrangerAutomation></ClipTimeable></MainSequencer><DeviceChain><Devices>" +
       devices + "</Devices></DeviceChain></DeviceChain></MidiTrack></Tracks>" + tuning + "</LiveSet></Ableton>";
  return {x.begin(), x.end()};
}
std::string tuningXml(const std::vector<std::pair<double, std::string>>& notes, int refIndex, double refHz, int minIndex) {
  auto ratio = [](const std::string& r) {
    const size_t s = r.find('/');
    return s == std::string::npos ? std::string("<Value />")
                                  : "<Value><TuningRatio Id=\"0\"><Numerator Value=\"" + r.substr(0, s) + "\" /><Denominator Value=\"" + r.substr(s + 1) +
                                        "\" /></TuningRatio></Value>";
  };
  std::string x = "<TuningSystems><TuningSystem Id=\"1\"><NoteTunings>";
  for (const auto& [cents, r] : notes)
    x += "<NoteTuning><Cents Value=\"" + std::to_string(cents) + "\" /><TuningRatio>" + ratio(r) + "</TuningRatio></NoteTuning>";
  return x + "</NoteTunings><PseudoOctaveInCents Value=\"1200\" /><PseudoOctaveAsRatio>" + ratio("2/1") +
         "</PseudoOctaveAsRatio><ReferencePitch><Octave Value=\"4\" /><NoteIndexWithinOctave Value=\"" + std::to_string(refIndex) +
         "\" /><FrequencyInHz Value=\"" + std::to_string(refHz) + "\" /></ReferencePitch><AllowedNoteRange><MinOctave Value=\"-1\" />"
         "<MinNoteIndexWithinOctave Value=\"" + std::to_string(minIndex) +
         "\" /></AllowedNoteRange><TuningSystemName Value=\"The Tuning\" /></TuningSystem></TuningSystems>";
}
// 15 equal steps of the octave, note 0 of octave 4 at 698.22058 Hz, the lowest note 11 of octave −1.
std::string fifteen() {
  std::vector<std::pair<double, std::string>> n;
  for (int i = 0; i < 15; ++i) n.emplace_back(80.0 * i, i == 0 ? "1/1" : "");
  return tuningXml(n, 0, 698.220581, 11);
}

struct Tuned {
  Fixture f;
  ops::AlsImportReport rep;
  Tuned(const std::string& tuning, const std::vector<int>& keys, bool replace, const std::string& devices = "") {
    const pq::Result<AlsSet> set = parseAls(tunedSet(tuning, keys, devices));
    REQUIRE_MESSAGE(set.ok(), (set.ok() ? "" : set.error().message));
    ops::AlsImportOptions opt;
    opt.replaceProject = replace;
    auto e = ops::importAls(f.doc(), f.store.ids(), *set, opt, &rep);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? "" : e.error().message));
    commit(f.store, e);
    for (const std::string& n : rep.notes_) MESSAGE(n);
  }
  const TuningDef& def() const { return *effectiveTuningRef(f.doc(), *findTrack(f.doc(), named(f.doc(), "T")->id)).def; }
  // Each note's Hz and its MIDI key, in time order.
  std::vector<std::pair<double, int>> notes() const {
    const auto r = resolveTrackPitches(f.doc(), named(f.doc(), "T")->id);
    REQUIRE(r.ok());
    REQUIRE(r->clips.size() == 1);
    const DegreeKeyMap keys(&def());
    std::vector<std::pair<double, int>> v;
    size_t i = 0;
    for (const Note& n : named(f.doc(), "T")->clips.at(0).clip->notes) {
      const NotePitch& p = r->clips[0].notes.at(i++);
      REQUIRE(p.hz.has_value());
      v.emplace_back(*p.hz, midiKeyOf(n.pitch, p.keyDegree, *p.hz, keys));
    }
    return v;
  }
};

}  // namespace

TEST_CASE("als: a set in 15 equal steps plays at Live's pitches — a replaced project has it as its only new tuning, tracks added to "
          "a project have it for themselves; every note keeps its MIDI key") {
  const std::vector<int> keys{14, 53, 59, 63, 64, 79};
  // (Live's own recordings of keys 14, 53, 59 and 63 of such a set: 69.2, 418.9, 553.1 and 665.5 Hz.)
  const std::vector<double> hz{69.28, 420.0, 554.2, 666.7, 698.2206, 1396.441};
  for (const bool replace : {true, false}) {
    CAPTURE(replace);
    const Tuned t(fifteen(), keys, replace);
    REQUIRE(t.def().edo() != nullptr);
    CHECK(t.def().edo()->n() == 15);
    CHECK(t.def().edo()->equaveRatio().has_value());
    const auto got = t.notes();
    REQUIRE(got.size() == keys.size());
    for (size_t i = 0; i < keys.size(); ++i) {
      CAPTURE(keys[i]);
      CHECK(got[i].first == doctest::Approx(hz[i]).epsilon(1e-3));
      CHECK(got[i].second == keys[i]);
    }
    CHECK(got[4].first == doctest::Approx(698.220581).epsilon(1e-7));
    CHECK(t.rep.tuning == "The Tuning");
    const Project& p = t.f.doc();
    const TuningSlot* def = defaultTuningOf(p);
    REQUIRE(def != nullptr);
    CHECK((def->name == "The Tuning") == replace);
    CHECK(named(p, "G")->tuning.mode == (replace ? TuningMode::Inherit : TuningMode::Main));
    CHECK(named(p, "T")->tuning.mode == TuningMode::Inherit);
    if (!replace) CHECK(named(p, "Lead") != nullptr);
  }
}

TEST_CASE("als: an instrument plug-in that is not on the set's tuning (MpePitchBendUsesTuning false) gets the raw keys; true or absent, "
          "and an effect: its own pitch out") {
  for (const char* flag : {"false", "true", ""}) {
    CAPTURE(std::string(flag));
    const std::string uses = *flag ? "<MpePitchBendUsesTuning Value=\"" + std::string(flag) + "\" />" : std::string();
    auto plugin = [&](int uid, int type) {
      return "<PluginDevice><On><Manual Value=\"true\" /></On>" + uses +
             "<PluginDesc><Vst3PluginInfo><Name Value=\"P\" /><Uid><Fields.0 Value=\"" + std::to_string(uid) +
             "\" /><Fields.1 Value=\"2\" /><Fields.2 Value=\"3\" /><Fields.3 Value=\"4\" /></Uid><DeviceType Value=\"" + std::to_string(type) +
             "\" /></Vst3PluginInfo></PluginDesc></PluginDevice>";
    };
    const Tuned t(fifteen(), {67}, true, plugin(1, 1) + plugin(9, 2));
    std::vector<const Device*> plugins;
    for (const DevicePtr& d : named(t.f.doc(), "T")->devices)
      if (isPluginDevice(*d)) plugins.push_back(d.get());
    REQUIRE(plugins.size() == 2);
    REQUIRE(plugins[0]->kind == DeviceKind::Instrument);
    CHECK((pluginPitchOut(*plugins[0]) == PluginPitchOut::Raw) == (std::string(flag) == "false"));
    CHECK((plugins[0]->setting(kPluginPitchOutSetting) != nullptr) == (std::string(flag) == "false"));
    CHECK(plugins[1]->setting(kPluginPitchOutSetting) == nullptr);
  }
}

TEST_CASE("als: an unequal tuning comes in as a scale on Live's note 0, ratios exact, on Live's keys; no tuning: the project's own") {
  // Five notes; the reference is note 2 (3/2) of octave 4 at 660 Hz: note 0 there is 440 Hz. The lowest note is 0 of octave
  // −1, so note 0 of octave 4 is key 25.
  const std::string xml = tuningXml({{0.0, "1/1"}, {203.910002, "9/8"}, {701.955001, "3/2"}, {800.0, ""}, {1000.0, ""}}, 2, 660.0, 0);
  const Tuned t(xml, {25, 27, 30, 28, 24, 0, 45}, true);
  const ScaleDef* s = t.def().scale();
  REQUIRE(s != nullptr);
  REQUIRE(s->scale.pitches.size() == 5);
  CHECK(t.def().referenceHz == doctest::Approx(440.0).epsilon(1e-5));
  CHECK(s->scale.pitches[1].kind == pq::tuning::ScalaPitch::Kind::Ratio);
  CHECK(s->scale.pitches[2].kind == pq::tuning::ScalaPitch::Kind::Cents);
  const auto got = t.notes();
  const std::vector<std::pair<double, int>> want{{440.0, 25}, {660.0, 27}, {880.0, 30}, {440.0 * std::exp2(800.0 / 1200.0), 28},
                                                 {220.0 * std::exp2(1000.0 / 1200.0), 24}, {440.0 / 32.0, 0}, {440.0 * 16.0, 45}};
  REQUIRE(got.size() == want.size());
  for (size_t i = 0; i < want.size(); ++i) {
    CAPTURE(want[i].second);
    CHECK(got[i].first == doctest::Approx(want[i].first).epsilon(1e-5));
    CHECK(got[i].second == want[i].second);
  }

  const Tuned none("<TuningSystems />", {57, 60}, true);
  CHECK(none.rep.tuning.empty());
  REQUIRE(none.def().edo() != nullptr);
  CHECK(none.def().edo()->n() == 12);
  CHECK(none.notes()[0].first == doctest::Approx(220.0).epsilon(1e-4));
}

// ---- AL.3: instruments, racks, plug-ins, device automation (tests/document/fixtures/als/instruments_set.xml) --------

namespace {

constexpr std::string_view kPannerUid = "01EFCDAB8291EBFA1122334455667788";  // the fixture's installed VST3

struct Imported {
  Fixture f;
  ops::AlsImportReport rep;
  Imported() {
    const fs::path dir = fs::temp_directory_path() / "pq_doc_als_instruments";
    std::error_code ec;
    fs::remove_all(dir, ec);
    for (const char* n : {"tone.wav", "kick.wav", "hat.wav"}) writeWav(dir / "Samples" / "Imported" / n, 48000, 48000);
    auto set = parseAls(readBytes(fs::path(std::string(PQ_TEST_DATA_DIR)) / "document" / "fixtures" / "als" / "instruments_set.xml"));
    REQUIRE_MESSAGE(set.ok(), (set.ok() ? "" : set.error().message));
    ops::AlsImportOptions opt;
    opt.replaceProject = true;
    opt.alsDir = pq::utf8Of(dir);
    opt.probe = probeWav;
    opt.findPlugin = [](std::string_view format, std::string_view uid) -> std::optional<PluginRef> {
      if (format != "vst3" || uid != kPannerUid) return std::nullopt;
      PluginRef r;
      r.format = "vst3";
      r.uid = std::string(uid);
      r.name = "Panner";
      r.vendor = "Test";
      r.mainIn = r.mainOut = 2;
      return r;
    };
    auto e = ops::importAls(f.doc(), f.store.ids(), *set, opt, &rep);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? "" : e.error().message));
    commit(f.store, e);
  }
  const Project& doc() const { return f.doc(); }
  const Track& track(std::string_view name) const {
    const Track* t = ::named(doc(), name);
    REQUIRE(t != nullptr);
    return *t;
  }
  // The shallowest block of `t` inside `root` (invalid: the track's own) that `pick` takes.
  template <class Pick>
  const Device* find(const Track& t, DeviceId root, const Pick& pick) const {
    std::vector<DeviceId> level{root};
    for (int depth = 0; depth < 10 && !level.empty(); ++depth) {
      std::vector<DeviceId> next;
      for (const DevicePtr& d : t.devices)
        if (std::find(level.begin(), level.end(), d->group) != level.end()) {
          if (pick(*d)) return d.get();
          if (isGroupDevice(*d)) next.push_back(d->id);
        }
      level = std::move(next);
    }
    return nullptr;
  }
  const Device* named(const Track& t, DeviceId root, std::string_view name) const {
    return find(t, root, [&](const Device& d) { return d.name == name; });
  }
  double units(const Track& t, DeviceId root, std::string_view name) const {
    const Device* d = find(t, root, [&](const Device& x) { return x.name == name && isValueDevice(x); });
    if (d == nullptr) {
      FAIL_CHECK("no value block " << std::string(name));
      return 0.0;
    }
    return valueBlockUnits(*d);
  }
  // A native engine's param in its units.
  static double meta(const Device& engine, std::string_view param) {
    const pq::meta::Type* t = pq::meta::findType(metaDeviceType(engine));
    REQUIRE(t != nullptr);
    const int32_t i = t->paramIndex(param);
    REQUIRE(i >= 0);
    const auto k = static_cast<size_t>(i);
    return pq::dsp::evalCurve(metaParamCurve(engine, "", *t, k), metaParamPosition(engine, "", *t, k));
  }
  static double setting(const Device& d, std::string_view name, double fallback) {
    for (const DeviceValue& v : d.settings)
      if (v.name == name) return v.value;
    return fallback;
  }
  const AutomationLane* lane(const Track& t, DeviceId dev, std::string_view param) const {
    for (const LanePtr& l : t.lanes)
      if (l->param == ParamRef::device(dev, param)) return l.get();
    return nullptr;
  }
  // The top-level blocks of a track in its list order.
  static std::vector<const Device*> tops(const Track& t) {
    std::vector<const Device*> v;
    for (const DevicePtr& d : t.devices)
      if (!d->group.valid()) v.push_back(d.get());
    return v;
  }
};

const Imported& imported() {
  static const Imported* i = new Imported();  // read once for the cases below
  return *i;
}

}  // namespace

TEST_CASE("als: Simpler → Sampler — the sample, root, region and loop, transpose / detune / gain, filter, envelope, one "
          "voice with glide") {
  const Imported& im = imported();
  const Track& t = im.track("Keys");
  const Device* s = im.named(t, {}, "Sampler");
  REQUIRE(s != nullptr);
  CHECK(isGroupDevice(*s));
  const DeviceId engineId = ops::samplerEngineOf(im.doc(), s->id);
  REQUIRE(engineId.valid());
  const Device& engine = *findDevice(im.doc(), engineId).device;
  CHECK(pq::meta::samplerSample(engine.metaAt("")->data.get()) != 0);
  CHECK(Imported::meta(engine, "root") == doctest::Approx(293.665).epsilon(1e-3));  // D4 (key 62)
  // Region 12000 … 36000 of 48000 frames; Length 0.5 of it; the loop the last quarter of what plays.
  CHECK(Imported::meta(engine, "start") == doctest::Approx(0.25).epsilon(1e-3));
  CHECK(Imported::meta(engine, "end") == doctest::Approx(0.5).epsilon(1e-3));
  CHECK(Imported::setting(engine, "loop", 1.0) == 1.0);  // Forward (the default when not written)
  CHECK(Imported::meta(engine, "loopStart") == doctest::Approx(0.4375).epsilon(1e-3));
  CHECK(Imported::meta(engine, "loopLength") == doctest::Approx(0.0625).epsilon(1e-3));
  CHECK(Imported::meta(engine, "transpose") == doctest::Approx(3.0).epsilon(1e-3));
  CHECK(Imported::meta(engine, "detune") == doctest::Approx(-10.0).epsilon(1e-3));
  CHECK(Imported::meta(engine, "gain") == doctest::Approx(-6.0).epsilon(1e-3));
  const Device* filter = im.named(t, s->id, "Filter");
  REQUIRE(filter != nullptr);
  CHECK(filter->active);
  CHECK(im.units(t, filter->id, "Type") == doctest::Approx(1.0));
  CHECK(im.units(t, filter->id, "Frequency") == doctest::Approx(800.0).epsilon(1e-3));
  CHECK(im.units(t, filter->id, "Stages") == doctest::Approx(2.0));
  const Device* envGroup = im.named(t, s->id, "Envelope");
  REQUIRE(envGroup != nullptr);
  const Device* env = im.find(t, envGroup->id, [](const Device& d) { return isMetaDevice(d) && metaDeviceType(d) == "envelope"; });
  REQUIRE(env != nullptr);
  CHECK(Imported::meta(*env, "attack") == doctest::Approx(0.01).epsilon(1e-3));
  CHECK(Imported::meta(*env, "decay") == doctest::Approx(0.3).epsilon(1e-3));
  CHECK(Imported::meta(*env, "sustain") == doctest::Approx(0.5).epsilon(1e-3));
  CHECK(Imported::meta(*env, "release") == doctest::Approx(0.2).epsilon(1e-3));
  CHECK(Imported::setting(*s, kGroupVoices, 0.0) == 1.0);
  CHECK(Imported::setting(*s, kGroupMono, 0.0) == 1.0);
  CHECK(Imported::setting(*s, kGroupGlide, 0.0) == doctest::Approx(0.1));
}

TEST_CASE("als: Sampler of two zones → an Instrument Rack of a Sampler per zone on its key / velocity zone") {
  const Imported& im = imported();
  const Track& t = im.track("Multi");
  const auto racks = findRacks(im.doc(), t);
  REQUIRE(racks.size() == 1);
  CHECK(racks[0].instrument);
  REQUIRE(racks[0].chains.size() == 2);
  const RackChain& lo = racks[0].chains[0];
  const RackChain& hi = racks[0].chains[1];
  CHECK(lo.name == "Low Zone");
  CHECK(hi.name == "High Zone");
  CHECK(lo.key.hi == doctest::Approx(440.0 * std::exp2((59 - 69) / 12.0)).epsilon(1e-6));
  CHECK(hi.key.lo == doctest::Approx(440.0 * std::exp2((60 - 69) / 12.0)).epsilon(1e-6));
  CHECK(zoneOff(lo.velocity, ZoneKind::Velocity, KeyZoneUnit::Hz));
  CHECK(hi.velocity.lo == 64.0);
  const Device* s = im.named(t, hi.id, "Sampler");
  REQUIRE(s != nullptr);
  const Device& engine = *findDevice(im.doc(), ops::samplerEngineOf(im.doc(), s->id)).device;
  CHECK(Imported::meta(engine, "root") == doctest::Approx(523.251).epsilon(1e-3));  // C5 (key 72)
  CHECK(Imported::setting(engine, "loop", 1.0) == 1.0);  // Forward (the default when not written)
  CHECK(Imported::meta(engine, "loopStart") == doctest::Approx(0.25).epsilon(1e-3));
  CHECK(Imported::meta(engine, "loopLength") == doctest::Approx(0.25).epsilon(1e-3));
}

TEST_CASE("als: Drum Rack → Drum Sampler — pads on Live's keys with their samples, names, mixer, choke group, the "
          "effect after the pad's Simpler; a macro onto a pad's Sampler") {
  const Imported& im = imported();
  const Track& t = im.track("Drums");
  const std::vector<DrumKit> kits = drumKits(im.doc(), t);
  REQUIRE(kits.size() == 1);
  const DrumKit& kit = kits[0];
  const DrumPad* kick = nullptr;
  const DrumPad* hat = nullptr;
  for (const DrumPad& p : kit.pads) {
    if (p.name == "Kick") kick = &p;
    if (p.name == "Closed Hat") hat = &p;
  }
  REQUIRE(kick != nullptr);
  REQUIRE(hat != nullptr);
  CHECK(kick->key == 36);  // Live's ReceivingNote 92
  CHECK(hat->key == 42);
  CHECK(kick->sample != 0);
  CHECK(hat->sample != 0);
  CHECK(kick->sample != hat->sample);
  CHECK(kick->choke == 0);
  CHECK(hat->choke == 1);
  const std::optional<RackInfo> rack = rackOf(im.doc(), kit.rack);
  REQUIRE(rack.has_value());
  const RackChain* kc = rack->findChain(kick->chain);
  REQUIRE(kc != nullptr);
  CHECK(kc->volumeDb == doctest::Approx(-6.0206f).epsilon(1e-3));
  CHECK(kc->pan == doctest::Approx(-0.25f));
  const Device* sat = im.named(t, hat->chain, "Saturator");  // the effect after the pad's Simpler
  REQUIRE(sat != nullptr);
  CHECK(im.units(t, sat->id, "Drive") == doctest::Approx(4.0).epsilon(1e-3));
  // Macro 1 "Tune" (96 of 127) → the kick's transpose over −12 … 12.
  CHECK(rack->macroName(0) == "Tune");
  CHECK(rack->macros[0].value == doctest::Approx(96.0).epsilon(1e-3));
  REQUIRE(rack->mappings.size() == 1);
  CHECK(rack->mappings[0].device == kick->engine);
  CHECK(rack->mappings[0].param == "transpose");
  const Device& engine = *findDevice(im.doc(), kick->engine).device;
  const pq::meta::Type* st = pq::meta::findType("sampler");
  const pq::dsp::Curve cv = metaParamCurve(engine, "", *st, static_cast<size_t>(st->paramIndex("transpose")));
  CHECK(pq::dsp::evalCurve(cv, rack->mappings[0].min) == doctest::Approx(-12.0).epsilon(1e-3));
  CHECK(pq::dsp::evalCurve(cv, rack->mappings[0].max) == doctest::Approx(12.0).epsilon(1e-3));
  CHECK(Imported::setting(engine, "mode", -1.0) == 1.0);  // One-Shot
}

TEST_CASE("als: Instrument Rack → a rack — chains with their names, devices, mixers, activators and key zones; a macro "
          "with its range, value, name and automation") {
  const Imported& im = imported();
  const Track& t = im.track("Layers");
  const auto racks = findRacks(im.doc(), t);
  REQUIRE(racks.size() == 1);
  const RackInfo& r = racks[0];
  CHECK(r.instrument);
  REQUIRE(r.chains.size() == 2);
  CHECK(r.chains[0].name == "Low");
  CHECK(r.chains[1].name == "High");
  CHECK(r.chains[0].active);
  CHECK_FALSE(r.chains[1].active);
  CHECK(r.chains[1].volumeDb == doctest::Approx(-6.0206f).epsilon(1e-3));
  CHECK(r.chains[0].key.hi == doctest::Approx(440.0 * std::exp2((59 - 69) / 12.0)).epsilon(1e-6));
  CHECK(r.chains[1].key.lo == doctest::Approx(440.0 * std::exp2((60 - 69) / 12.0)).epsilon(1e-6));
  CHECK(im.named(t, r.chains[0].id, "Sampler") != nullptr);
  CHECK(im.named(t, r.chains[1].id, "Sampler") != nullptr);
  // Macro 2 "Bright" (64) → Low's filter frequency over 200 … 5000 Hz.
  CHECK(r.macroName(1) == "Bright");
  CHECK(r.macros[1].value == doctest::Approx(64.0).epsilon(1e-3));
  REQUIRE(r.mappings.size() == 1);
  const Device* filter = im.named(t, r.chains[0].id, "Filter");
  REQUIRE(filter != nullptr);
  const Device* freq = im.find(t, filter->id, [](const Device& d) { return d.name == "Frequency" && isValueDevice(d); });
  REQUIRE(freq != nullptr);
  CHECK(r.mappings[0].device == freq->id);
  const pq::dsp::Curve cv = *freq->curve(kValueParam);
  CHECK(pq::dsp::evalCurveUnits(cv, r.mappings[0].min) == doctest::Approx(200.0).epsilon(1e-3));
  CHECK(pq::dsp::evalCurveUnits(cv, r.mappings[0].max) == doctest::Approx(5000.0).epsilon(1e-3));
  // The macro's automation: 0 → 127 over two bars, as the macro block's 0 … 1.
  const AutomationLane* l = im.lane(t, r.macros[1].block, kValueParam);
  REQUIRE(l != nullptr);
  REQUIRE(l->points.size() == 2);
  CHECK(l->points[0].value == doctest::Approx(0.0f));
  CHECK(l->points[1].value == doctest::Approx(1.0f));
  CHECK(l->points[1].tick == 8 * kQ);
}

TEST_CASE("als: Audio Effect Rack → a rack of parallel chains (Saturator | Delay) with their mixers") {
  const Imported& im = imported();
  const Track& t = im.track("FX");
  const auto racks = findRacks(im.doc(), t);
  REQUIRE_FALSE(racks.empty());
  const RackInfo& r = racks[0];
  CHECK_FALSE(r.instrument);
  REQUIRE(r.chains.size() == 2);
  CHECK(r.chains[0].name == "Dirt");
  CHECK(r.chains[0].pan == doctest::Approx(0.5f));
  const Device* sat = im.named(t, r.chains[0].id, "Saturator");
  REQUIRE(sat != nullptr);
  CHECK(im.units(t, sat->id, "Drive") == doctest::Approx(6.0).epsilon(1e-3));
  CHECK(r.chains[1].name == "Echo");
  // Its Delay (full wet, no feedback): a rack of its own inside the chain, the Delay Tap at 250 ms, no feedback loop.
  const Device* tap = im.named(t, r.chains[1].id, "Delay Tap");
  REQUIRE(tap != nullptr);
  CHECK(im.units(t, tap->id, "Time") == doctest::Approx(0.25).epsilon(1e-3));
  CHECK(im.units(t, tap->id, "Mode") == 0.0);
  CHECK(im.named(t, r.chains[1].id, "Feedback") == nullptr);
}

TEST_CASE("als: PhaserNew → Phaser-Flanger; Delay → Dry | Wet rack (Delay Tap synced, its filter, the feedback loop)") {
  const Imported& im = imported();
  const Track& t = im.track("FX");
  const Device* ph = nullptr;
  for (const Device* d : Imported::tops(t))
    if (d->name == "Phaser-Flanger") ph = d;
  REQUIRE(ph != nullptr);
  CHECK(im.units(t, ph->id, "Mode") == 1.0);
  CHECK(im.units(t, ph->id, "Notches") == doctest::Approx(6.0));
  CHECK(im.units(t, ph->id, "Center") == doctest::Approx(2000.0).epsilon(1e-3));
  CHECK(im.units(t, ph->id, "Time") == doctest::Approx(0.004).epsilon(1e-3));
  CHECK(im.units(t, ph->id, "Feedback") == doctest::Approx(0.5).epsilon(1e-3));
  CHECK(im.units(t, ph->id, "Invert") == 1.0);
  CHECK(im.units(t, ph->id, "Safe Bass") == doctest::Approx(100.0).epsilon(1e-3));
  CHECK(im.units(t, ph->id, "LFO Amount") == doctest::Approx(0.8).epsilon(1e-3));
  CHECK(im.units(t, ph->id, "Rate") == doctest::Approx(0.5).epsilon(1e-3));
  // The switched-off Delay: a rack of Dry at 0.7 and Wet at 0.3 inside one group that is off (it passes its input on; the
  // two chains, each switched off, passed it on twice).
  const RackInfo* delay = nullptr;
  const auto racks = findRacks(im.doc(), t);
  for (const RackInfo& r : racks)
    if (r.chains.size() == 2 && r.chains[0].name == "Dry" && r.parent.valid() && !findDevice(im.doc(), r.parent).device->active) delay = &r;
  REQUIRE(delay != nullptr);
  CHECK(delay->chains[0].volumeDb == doctest::Approx(20.0 * std::log10(0.7)).epsilon(1e-3));
  CHECK(delay->chains[1].volumeDb == doctest::Approx(20.0 * std::log10(0.3)).epsilon(1e-3));
  CHECK(delay->chains[0].group->active);
  CHECK(delay->chains[1].group->active);
  const Device* around = findDevice(im.doc(), delay->parent).device;
  CHECK_FALSE(around->group.valid());
  CHECK(around->name == "Delay");
  const DeviceId wet = delay->chains[1].id;
  const Device* tap = im.named(t, wet, "Delay Tap");
  REQUIRE(tap != nullptr);
  CHECK(im.units(t, tap->id, "Mode") == 1.0);
  CHECK(noteValues()[static_cast<size_t>(im.units(t, tap->id, "Sync"))].beats == doctest::Approx(1.0));  // 4 sixteenths
  const Device* band = im.named(t, wet, "Filter");
  REQUIRE(band != nullptr);
  CHECK(im.units(t, band->id, "Type") == 2.0);
  CHECK(im.units(t, band->id, "Frequency") == doctest::Approx(1500.0).epsilon(1e-3));
  CHECK(im.units(t, band->id, "Q") == doctest::Approx(2.0 / 3.0).epsilon(1e-3));
  const Device* fb = im.named(t, wet, "Feedback");
  REQUIRE(fb != nullptr);
  CHECK(im.units(t, fb->id, "Gain") == doctest::Approx(20.0 * std::log10(0.4)).epsilon(1e-3));
  bool into = false, outOf = false;  // band → Feedback → Delay Tap
  for (const Wire& w : wiresOf(im.doc())) {
    into = into || (w.from == band->id && w.to == fb->id);
    outOf = outOf || (w.from == fb->id && w.to == tap->id);
  }
  CHECK(into);
  CHECK(outOf);
}

TEST_CASE("als: VST3 by class id — the installed one with its state, a missing one as a placeholder, a VST2 listed") {
  const Imported& im = imported();
  const Track& t = im.track("FX");
  std::vector<const Device*> plugins;
  for (const DevicePtr& d : t.devices)
    if (isPluginDevice(*d)) plugins.push_back(d.get());
  REQUIRE(plugins.size() == 2);
  CHECK(plugins[0]->plugin->uid == kPannerUid);
  CHECK(plugins[0]->plugin->vendor == "Test");  // the scanner's description
  CHECK(plugins[1]->plugin->uid == "01000000000002000000000300000004");  // l1 LE, l2 as two LE halves, l3 / l4 BE
  CHECK(plugins[1]->plugin->name == "Gone Verb");
  CHECK(im.rep.missingPlugins == std::vector<std::string>{"Gone Verb"});
  REQUIRE(im.rep.pluginStates.size() == 1);
  CHECK(im.rep.pluginStates[0].first == plugins[0]->id);
  const std::string id = "vst3:" + std::string(kPannerUid);
  std::vector<uint8_t> want{'P', 'Q', 'P', 'S', static_cast<uint8_t>(id.size()), 0, 0, 0};
  want.insert(want.end(), id.begin(), id.end());
  // (The VST3 part's own magic: this case asked for the host's a second time, which no plug-in's loader takes.)
  for (const int b : std::initializer_list<int>{'P', 'Q', 'V', '3', 4, 0, 0, 0, 0x0A, 0x0B, 0x0C, 0x0D, 1, 0, 0, 0, 0xFF}) want.push_back(static_cast<uint8_t>(b));
  CHECK(im.rep.pluginStates[0].second == want);
  const std::vector<std::string>& skipped = im.rep.skippedDevices;
  CHECK(std::find(skipped.begin(), skipped.end(), "PluginDevice (Old Two)") != skipped.end());
}

TEST_CASE("als: device-parameter automation → lanes on the mapped parameters, values converted") {
  const Imported& im = imported();
  {  // the Simpler's transpose (semitones) → the Sampler engine's transpose, as knob positions
    const Track& t = im.track("Keys");
    const DeviceId engineId = ops::samplerEngineOf(im.doc(), im.named(t, {}, "Sampler")->id);
    const AutomationLane* l = im.lane(t, engineId, "transpose");
    REQUIRE(l != nullptr);
    REQUIRE(l->points.size() == 2);
    const Device& engine = *findDevice(im.doc(), engineId).device;
    const pq::meta::Type* st = pq::meta::findType("sampler");
    const pq::dsp::Curve cv = metaParamCurve(engine, "", *st, static_cast<size_t>(st->paramIndex("transpose")));
    CHECK(pq::dsp::evalCurve(cv, l->points[0].value) == doctest::Approx(0.0).epsilon(1e-3));
    CHECK(pq::dsp::evalCurve(cv, l->points[1].value) == doctest::Approx(12.0).epsilon(1e-3));
    CHECK(l->points[1].tick == 4 * kQ);
  }
  const Track& t = im.track("FX");
  {  // Phaser-Flanger's Dry/Wet (BR21.B: the strip's Mix block)
    const Device* ph = nullptr;
    for (const Device* d : Imported::tops(t))
      if (d->name == "Phaser-Flanger") ph = d;
    REQUIRE(ph != nullptr);
    const Device* dw = im.find(t, ph->id, [](const Device& d) { return d.name == "Mix" && isGroupMixBlock(d); });
    REQUIRE(dw != nullptr);
    const AutomationLane* l = im.lane(t, dw->id, kValueParam);
    REQUIRE(l != nullptr);
    REQUIRE(l->points.size() == 2);
    const pq::dsp::Curve cv = *dw->curve(kValueParam);
    CHECK(pq::dsp::evalCurveUnits(cv, l->points[0].value) == doctest::Approx(0.2).epsilon(1e-3));
    CHECK(pq::dsp::evalCurveUnits(cv, l->points[1].value) == doctest::Approx(0.9).epsilon(1e-3));
  }
  {  // the plug-in's parameter 7 (normalised: as it is)
    const Device* plug = nullptr;
    for (const DevicePtr& d : t.devices)
      if (isPluginDevice(*d) && d->plugin->uid == kPannerUid) plug = d.get();
    REQUIRE(plug != nullptr);
    const AutomationLane* l = im.lane(t, plug->id, pluginParamName(7));
    REQUIRE(l != nullptr);
    REQUIRE(l->points.size() == 2);
    CHECK(l->points[0].value == doctest::Approx(0.25f));
    CHECK(l->points[1].value == doctest::Approx(0.75f));
  }
  CHECK(im.rep.deviceAutomation == 4);  // + the Layers macro's
  CHECK(im.rep.skippedAutomation == 0);
  CHECK(im.rep.macroMappings == 2);
  CHECK(im.rep.skippedMacroMappings == 0);
  for (const std::string& n : im.rep.notes_) MESSAGE(n);
  CHECK(im.rep.notes_.empty());
}

TEST_CASE("als: the imported instruments, racks and plug-ins lower") {
  const Imported& im = imported();
  static std::unique_ptr<DeviceLibrary> lib = [] {
    auto r = loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  LowerOptions lo;
  lo.library = &lib->library();
  lo.devices = lib.get();
  lo.slotOf = [](TrackId) { return 0u; };
  lo.clipSlotOf = [](TrackId) { return 0u; };
  auto low = lower(im.doc(), lo);
  CHECK_MESSAGE(low.ok(), (low.ok() ? std::string() : low.error().message));
}
