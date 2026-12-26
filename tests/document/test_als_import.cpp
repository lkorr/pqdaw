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
#include "pq/document/edit_tracks.h"
#include "pq/document/devices.h"
#include "pq/document/drum_kit.h"
#include "pq/document/instrument_groups.h"
#include "pq/document/lower.h"
#include "pq/document/meta.h"
#include "pq/document/midi_key.h"
#include "pq/document/pitch_resolve.h"
#include "pq/document/edit_meta.h"
#include "pq/document/modules_effects.h"
#include "pq/document/modules_eq.h"
#include "pq/document/modules_lanes.h"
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
    CHECK(names == std::vector<std::string>{"Collision", "Eq8", "Eq8"});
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
  // AL.2: the two EQ Eights, the return's Reverb and the master's Limiter as ours; the Collision listed.
  CHECK(rep.devices == 4);
  CHECK(rep.skippedDevices == std::vector<std::string>{"Collision"});
  CHECK(rep.lines().size() >= 4);
  // What the devices became — the modules on the tracks' paths in order, the parameters in our units.
  std::vector<const Device*> eqs;
  for (const DevicePtr& d : keys.devices)
    if (!d->group.valid() && d->name == "EQ") eqs.push_back(d.get());
  REQUIRE(eqs.size() == 2);
  CHECK(eqs[0]->active);
  CHECK_FALSE(eqs[1]->active);
  // The set's Collision is not ours: no instrument in its place (not a new track's own either), and the report says whose it was.
  for (const DevicePtr& d : keys.devices)
    if (!d->group.valid()) CHECK(d->name == "EQ");
  CHECK(rep.missingInstruments == std::vector<std::string>{"Keys (Collision)"});
  bool said = false;
  for (const std::string& l : rep.lines()) said = said || (l.find("Silent") != std::string::npos && l.find("Keys (Collision)") != std::string::npos);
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
  const OneTrack rack({alsRack("InstrumentGroupDevice", {{alsDevice("OriginalSimpler")}, {alsDevice("Collision")}})}, AlsTrack::Kind::Midi);
  CHECK(rack.tops().size() == 2);  // its two chains
  CHECK(rack.rep.missingInstruments == std::vector<std::string>{"T (Collision)"});
  AlsDevice vst = alsDevice("PluginDevice");
  vst.pluginFormat = "vst2";
  vst.pluginName = "Old Synth";
  vst.pluginInstrument = true;
  const OneTrack two({vst}, AlsTrack::Kind::Midi);
  CHECK(two.tops().empty());
  CHECK(two.rep.missingInstruments == std::vector<std::string>{"T (Old Synth)"});
}

TEST_CASE("als: Live 12.2's Auto Filter (AutoFilter2) — Hz and seconds as they are, its types and Morph, its LFO's rates (the slowest "
          "first); a type of its own is named") {
  const OneTrack t({alsDevice("AutoFilter2", {{"Filter_Type", 1.0}, {"Filter_Slope", 0.0}, {"Filter_Frequency", 432.0},
                                              {"Filter_Drive", 0.5}, {"Lfo_Amount", 0.3}, {"Lfo_Waveform", 7.0}, {"Lfo_TimeMode", 2.0},
                                              {"Lfo_SyncedRate", 17.0}, {"Lfo_Phase", 90.0}, {"Lfo_PhaseOffset", 180.0},
                                              {"Lfo_Smoothing", 0.25}, {"Envelope_Amount", -0.4}, {"Envelope_Attack", 0.02},
                                              {"Envelope_Release", 0.5}, {"DryWet", 0.75}}),
                    alsDevice("AutoFilter2", {{"Filter_Type", 4.0}, {"Filter_Morph", 0.25}, {"Lfo_TimeMode", 3.0}, {"Lfo_SyncedRate", 12.0}}),
                    alsDevice("AutoFilter2", {{"Lfo_TimeMode", 1.0}, {"Lfo_Time", 4.0}, {"Lfo_StereoMode", 1.0}, {"Lfo_Spin", 0.5},
                                              {"SoftClipOn", 1.0}}),
                    alsDevice("AutoFilter2", {{"Lfo_TimeMode", 5.0}, {"Lfo_Sixteenth", 2.0}}),
                    alsDevice("AutoFilter2", {{"Filter_Type", 9.0}})});
  const std::vector<const Device*> d = t.tops();
  REQUIRE(d.size() == 4);
  for (const Device* x : d) CHECK(x->name == "Auto Filter");
  auto beats = [&](size_t i) { return lfoSyncRateBeats(static_cast<size_t>(std::lround(t.units(d[i]->id, "Sync Rate")))); };
  CHECK(t.units(d[0]->id, "Type") == 1.0);
  CHECK(t.units(d[0]->id, "Stages") == 1.0);
  CHECK(t.units(d[0]->id, "Frequency") == doctest::Approx(432.0).epsilon(1e-3));
  CHECK(t.units(d[0]->id, "Drive") == doctest::Approx(12.0).epsilon(1e-3));
  CHECK(t.units(d[0]->id, "LFO Amount") == doctest::Approx(0.3).epsilon(1e-3));
  CHECK(t.units(d[0]->id, "Env Amount") == doctest::Approx(-0.4).epsilon(1e-3));
  CHECK(t.units(d[0]->id, "Mix") == doctest::Approx(0.75).epsilon(1e-3));
  CHECK(t.units(d[0]->id, "Attack") == doctest::Approx(0.02).epsilon(1e-3));
  CHECK(t.units(d[0]->id, "Release") == doctest::Approx(0.5).epsilon(1e-3));
  CHECK(t.units(d[0]->id, "Shape") == 5.0);  // S & H: our Random
  CHECK(t.units(d[0]->id, "Sync") == 1.0);
  CHECK(beats(0) == doctest::Approx(0.25));  // 1/16
  CHECK(t.units(d[0]->id, "Stereo Phase") == doctest::Approx(0.25).epsilon(1e-3));
  CHECK(t.units(d[0]->id, "Phase") == doctest::Approx(0.5).epsilon(1e-3));
  CHECK(t.units(d[0]->id, "Smooth") == doctest::Approx(0.25).epsilon(1e-3));
  CHECK(t.units(d[1]->id, "Type") == 2.0);  // Morph's quarter: band pass
  CHECK(t.units(d[1]->id, "Stages") == 2.0);
  CHECK(beats(1) == doctest::Approx(2.0 / 3.0));  // a triplet quarter
  CHECK(t.units(d[2]->id, "Sync") == 0.0);
  CHECK(t.units(d[2]->id, "Rate") == doctest::Approx(0.25).epsilon(1e-3));
  CHECK(t.units(d[2]->id, "Spin") == doctest::Approx(0.5).epsilon(1e-3));
  CHECK(beats(3) == doctest::Approx(0.5));
  auto noted = [&](std::string_view s) {
    return std::any_of(t.rep.notes_.begin(), t.rep.notes_.end(), [&](const std::string& n) { return n.find(s) != std::string::npos; });
  };
  CHECK(noted("Vowel"));
  CHECK(noted("Auto Filter: the output's soft clip not imported (T)"));
  CHECK(t.rep.notes_.size() == 2);
}

TEST_CASE("als: Live's Multiband Dynamics is a Multiband Compressor with its numbers; a split that is off is one band fewer") {
  // OTT, Flatline (its high split off), and one with its low split off, Peak, a hard knee, a band off and one soloed.
  const std::map<std::string, double> ott = {
      {"SplitLowMidOn", 1.0}, {"SplitMidHighOn", 1.0}, {"SplitLowMid", 88.2818}, {"SplitMidHigh", 2500.0}, {"SoftKnee", 1.0},
      {"EnvelopeIsPeak", 0.0}, {"OutputGain", 0.0}, {"GlobalAmount", 1.0}, {"GlobalTime", 1.0},
      {"InputGainLow", 5.2}, {"InputGainMid", 5.2}, {"InputGainHigh", 5.2}, {"GainLow", 10.3}, {"GainMid", 5.7}, {"GainHigh", 10.3},
      {"AboveThresholdLow", -33.75}, {"AboveThresholdMid", -30.25}, {"AboveThresholdHigh", -35.5},
      {"BelowThresholdLow", -40.75}, {"BelowThresholdMid", -41.75}, {"BelowThresholdHigh", -40.75},
      {"AboveRatioLow", -0.985}, {"AboveRatioMid", -0.985}, {"AboveRatioHigh", -1.0},
      {"BelowRatioLow", 0.76}, {"BelowRatioMid", 0.76}, {"BelowRatioHigh", 0.76},
      {"AttackLow", 47.85}, {"AttackMid", 22.36}, {"AttackHigh", 13.465}, {"ReleaseLow", 282.36}, {"ReleaseMid", 282.36}, {"ReleaseHigh", 131.95}};
  std::map<std::string, double> flat = ott;
  flat["SplitMidHighOn"] = 0.0, flat["SplitLowMid"] = 66.202, flat["GlobalAmount"] = 0.84, flat["GlobalTime"] = 10.0, flat["OutputGain"] = 6.3;
  std::map<std::string, double> upper = ott;
  upper["SplitLowMidOn"] = 0.0, upper["SoftKnee"] = 0.0, upper["EnvelopeIsPeak"] = 1.0, upper["ActiveMid"] = 0.0, upper["SoloHigh"] = 1.0;
  upper["SideChain/OnOff"] = 1.0, upper["BelowRatioHigh"] = -1.355;
  const OneTrack t({alsDevice("MultibandDynamics", ott), alsDevice("MultibandDynamics", flat), alsDevice("MultibandDynamics", upper, false)});
  const std::vector<const Device*> d = t.tops();
  REQUIRE(d.size() == 3);
  auto near = [](double v) { return doctest::Approx(v).epsilon(1e-3); };
  auto info = [&](size_t i) {
    const std::optional<MultibandInfo> x = multibandInfo(t.f.doc(), d[i]->id);
    REQUIRE(x.has_value());
    CHECK(x->dynamics);
    return *x;
  };
  auto at = [&](DeviceId v) { return valueBlockUnits(*findDevice(t.f.doc(), v).device); };
  const MultibandInfo a = info(0), b = info(1), c = info(2);
  REQUIRE(a.bands == 3);
  CHECK(at(a.crossover[0]) == near(88.2818));
  CHECK(at(a.crossover[1]) == near(2500.0));
  CHECK(at(a.knee) == near(6.0));
  CHECK(at(a.detector) == 1.0);
  CHECK(at(a.amount) == near(1.0));
  const double gain[] = {10.3, 5.7, 10.3}, above[] = {-33.75, -30.25, -35.5}, attack[] = {0.04785, 0.02236, 0.013465};
  for (size_t k = 0; k < 3; ++k) {
    CAPTURE(k);
    CHECK(at(a.band[k].input) == near(5.2));
    CHECK(at(a.band[k].gain) == near(gain[k]));
    CHECK(at(a.band[k].above) == near(above[k]));
    CHECK(at(a.band[k].aboveRatio) == near(k == 2 ? -1.0 : -0.985));
    CHECK(at(a.band[k].below) == near(k == 1 ? -41.75 : -40.75));
    CHECK(at(a.band[k].belowRatio) == near(0.76));
    CHECK(at(a.band[k].attack) == near(attack[k]));
    CHECK(at(a.band[k].release) == near(k == 2 ? 0.13195 : 0.28236));
    CHECK(at(a.band[k].active) == 1.0);
  }
  REQUIRE(b.bands == 2);  // Low and Mid stay
  CHECK(at(b.crossover[0]) == near(66.202));
  CHECK(at(b.band[0].gain) == near(10.3));
  CHECK(at(b.band[1].gain) == near(5.7));
  CHECK(at(b.amount) == near(0.84));
  CHECK(at(b.time) == near(10.0));
  CHECK(at(b.output) == near(6.3));
  REQUIRE(c.bands == 2);  // Mid and High stay
  CHECK_FALSE(d[2]->active);
  CHECK(at(c.crossover[0]) == near(2500.0));
  CHECK(at(c.knee) == near(0.0));
  CHECK(at(c.detector) == 0.0);
  CHECK(at(c.band[0].active) == 0.0);
  CHECK(at(c.band[0].gain) == near(0.0));  // (a band that is off: Live passes it as it is)
  CHECK(at(c.band[1].gain) == near(10.3));
  CHECK(at(c.band[1].belowRatio) == near(-1.355));
  CHECK(at(c.band[1].solo) == 1.0);
  CHECK(t.rep.notes_ == std::vector<std::string>{"Multiband Compressor: its sidechain (the bands hear their own sound) not imported (T)"});
}

TEST_CASE("als: a Multiband Dynamics' split switches are read from the file; an envelope on a band's threshold is a lane") {
  const std::string x = R"(<Ableton MajorVersion="5" Creator="Ableton Live 12.2"><LiveSet><Tracks><AudioTrack Id="1"><Name><EffectiveName Value="T" /></Name>
<DeviceChain><DeviceChain><Devices><MultibandDynamics Id="0"><On><Manual Value="true" /></On><SplitLowMidOn Value="true" /><SplitMidHighOn Value="false" />
<SplitLowMid><Manual Value="150" /></SplitLowMid><SoloMid Value="true" /></MultibandDynamics></Devices></DeviceChain></DeviceChain></AudioTrack></Tracks></LiveSet></Ableton>)";
  auto set = parseAls(std::vector<uint8_t>(x.begin(), x.end()));
  REQUIRE_MESSAGE(set.ok(), (set.ok() ? "" : set.error().message));
  REQUIRE(set->tracks.size() == 1);
  REQUIRE(set->tracks[0].devices.size() == 1);
  AlsDevice m = set->tracks[0].devices[0];
  CHECK(m.param("SplitLowMidOn", -1.0) == 1.0);
  CHECK(m.param("SplitMidHighOn", -1.0) == 0.0);
  CHECK(m.param("SoloMid", -1.0) == 1.0);
  CHECK(m.param("SoloLow", -1.0) == 0.0);
  m.automation["AboveThresholdLow"] = {{0.0, -30.0}, {4.0, -10.0}};
  m.automation["AboveThresholdHigh"] = m.automation["AboveThresholdLow"];  // (of the band that is gone: not heard)
  const OneTrack t({m});
  CHECK(t.rep.deviceAutomation == 1);
  CHECK(t.rep.notes_.empty());
}

// ---- Operator ------------------------------------------------------------------------------------------------------

namespace {

// Whether a wire goes from block `from` to block `to` (or into a block inside it).
bool wired(const OneTrack& t, DeviceId from, DeviceId to) {
  for (const Wire& w : wiresOf(t.f.doc()))
    if (w.from == from && (w.to == to || groupContains(t.track().devices, to, w.to))) return true;
  return false;
}
DeviceId block(const OneTrack& t, DeviceId root, std::string_view name) {  // directly in `root`
  for (const DevicePtr& d : t.track().devices)
    if (d->group == root && d->name == name) return d->id;
  FAIL_CHECK("no " << std::string(name));
  return {};
}

}  // namespace

TEST_CASE("als: Operator — pitch, levels (a modulator's twice Live's), envelopes, the algorithm's cables, filter, voices; what is "
          "not ours is named") {
  std::map<std::string, double> p{{"Globals/Algorithm", 7.0}, {"Globals/Transpose", -12.0}, {"Globals/Volume", 0.5},
                                  {"Globals/NumVoices", 0.0}, {"Globals/PortamentoOn", 1.0}, {"Globals/PortamentoTime", 80.0},
                                  {"Globals/SpreadAmount", 40.0}};
  auto osc = [&](int i, double coarse, double fine, double volume) {
    const std::string o = "Operator." + std::to_string(i) + "/";
    p[o + "IsOn"] = 1.0, p[o + "Tune/Coarse"] = coarse, p[o + "Tune/Fine"] = fine, p[o + "Volume"] = volume;
    p[o + "Envelope/AttackLevel"] = 0.000316, p[o + "Envelope/DecayLevel"] = 1.0, p[o + "Envelope/SustainLevel"] = 1.0;
  };
  osc(0, 2.0, 500.0, 1.0);
  osc(1, 0.0, 0.0, 0.25);
  osc(2, 20.0, 0.0, 0.4);
  osc(3, 3.0, 0.0, 0.1);
  p["Operator.1/Envelope/DecayLevel"] = 0.5, p["Operator.1/Envelope/SustainLevel"] = 0.125;
  p["Operator.1/Envelope/DecayTime"] = 250.0;
  p["Filter/OnOff"] = 1.0, p["Filter/Type"] = 4.0, p["Filter/Morph"] = 0.5, p["Filter/Frequency"] = 900.0, p["Filter/Slope"] = 1.0;
  p["Filter/FrequencyKeyScale"] = 100.0;
  const OneTrack t({alsDevice("Operator", p)}, AlsTrack::Kind::Midi);
  REQUIRE(t.tops().size() == 1);
  const DeviceId m = t.tops()[0]->id;
  CHECK(t.tops()[0]->name == "Operator");
  CHECK(t.rep.devices == 1);
  CHECK(t.rep.missingInstruments.empty());
  CHECK(t.units(m, "Coarse A") == doctest::Approx(2.0));
  CHECK(t.units(m, "Coarse B") == doctest::Approx(0.5));  // Live's 0
  CHECK(t.units(m, "Coarse C") == doctest::Approx(20.0));
  CHECK(t.units(block(t, m, "Phase Accumulator A"), "Pitch") == doctest::Approx(1200.0 * std::log2(1.5) - 1200.0).epsilon(1e-4));
  CHECK(t.units(block(t, m, "Phase Accumulator B"), "Pitch") == doctest::Approx(-1200.0).epsilon(1e-4));
  CHECK(t.units(m, "Level B") == doctest::Approx(0.25 * 0.5 * 2.0).epsilon(1e-4));  // its volume, its envelope's peak, 2 cycles
  CHECK(t.units(m, "Level C") == doctest::Approx(0.4).epsilon(1e-4));               // a carrier
  CHECK(t.units(m, "Level D") == doctest::Approx(0.2).epsilon(1e-4));
  CHECK(t.units(m, "Volume") == doctest::Approx(0.5).epsilon(1e-4));
  const Device* env = nullptr;
  for (const DevicePtr& d : t.track().devices)
    if (d->group == block(t, m, "Envelope B") && isMetaDevice(*d)) env = d.get();
  REQUIRE(env != nullptr);
  const pq::meta::Type* type = pq::meta::findType("envelope");
  auto inEnv = [&](const char* name) {
    const auto i = static_cast<size_t>(type->paramIndex(name));
    return pq::dsp::evalCurveUnits(metaParamCurve(*env, "", *type, i), metaParamPosition(*env, "", *type, i));
  };
  CHECK(inEnv("sustain") == doctest::Approx(0.25).epsilon(1e-3));  // of the peak
  CHECK(inEnv("decay") == doctest::Approx(0.25).epsilon(1e-3));
  // Live's algorithm 8: B > A | D > C.
  const DeviceId filter = block(t, m, "Filter");
  CHECK(wired(t, block(t, m, "x level B"), block(t, m, "Phase Accumulator A")));
  CHECK(wired(t, block(t, m, "x level D"), block(t, m, "Phase Accumulator C")));
  CHECK_FALSE(wired(t, block(t, m, "x level C"), block(t, m, "Phase Accumulator B")));
  CHECK(wired(t, block(t, m, "x level C"), filter));
  CHECK(wired(t, block(t, m, "Envelope A"), filter));
  CHECK_FALSE(wired(t, block(t, m, "x level B"), filter));
  CHECK(t.units(filter, "Type") == doctest::Approx(1.0));  // Morph's middle: high pass
  CHECK(t.units(filter, "Stages") == doctest::Approx(2.0));
  CHECK(t.units(filter, "Frequency") == doctest::Approx(900.0).epsilon(1e-3));
  CHECK(wired(t, m, filter));  // the cutoff follows the note
  const GroupPolyphony poly = groupPolyphony(*t.tops()[0]);
  CHECK(poly.voices == 1);
  CHECK(poly.mono);
  CHECK(poly.glide == doctest::Approx(0.08));
  // Spread: the oscillators read the note's Hz in two channels 2 x 4 cents apart, and a modulated phase takes both.
  CHECK(t.units(m, "Spread") == doctest::Approx(4.0).epsilon(1e-4));
  for (const char* x : {"x coarse A", "x coarse B", "x coarse C", "x coarse D"}) {
    CHECK(wired(t, block(t, m, "x detune"), block(t, m, x)));
    CHECK_FALSE(wired(t, m, block(t, m, x)));
  }
  auto stereo = [&](const char* accumulator) {
    for (const DevicePtr& d : t.track().devices)
      if (d->group == block(t, m, accumulator) && d->name == "Phase") return d->setting(kValueStereoSetting) != nullptr;
    return false;
  };
  CHECK(stereo("Phase Accumulator A"));
  CHECK(stereo("Phase Accumulator C"));
  CHECK_FALSE(stereo("Phase Accumulator B"));
  CHECK(t.rep.notes_.empty());
}

TEST_CASE("als: Operator — an oscillator that is off, noise and a fixed frequency are silent, the last two named; the partials of "
          "a user wave are read from the set") {
  const OneTrack t({alsDevice("Operator", {{"Operator.0/WaveForm", 21.0}, {"Operator.1/IsOn", 0.0}, {"Operator.1/Volume", 0.5},
                                           {"Operator.2/Volume", 0.5}, {"Operator.2/Tune/FixedFrequencyOn", 1.0}})},
                   AlsTrack::Kind::Midi);
  REQUIRE(t.tops().size() == 1);
  CHECK(t.units(t.tops()[0]->id, "Level B") == 0.0);
  CHECK(t.units(t.tops()[0]->id, "Level C") == 0.0);
  CHECK(t.rep.notes_.size() == 2);
  const std::string x =
      "<?xml version=\"1.0\" encoding=\"UTF-8\"?><Ableton Creator=\"Ableton Live 12.2.7\"><LiveSet><Tracks><MidiTrack Id=\"2\"><DeviceChain>"
      "<DeviceChain><Devices><Operator Id=\"0\"><Operator.1><WaveForm><Manual Value=\"22\" /></WaveForm><UserHarmonics>"
      "<Harmonics.0 Value=\"1\" /><Harmonics.1 Value=\"0\" /><Harmonics.4 Value=\"0.25\" /><NumHarmonics Value=\"16\" />"
      "<ExpansionMode Value=\"0\" /><Normalize Value=\"false\" /></UserHarmonics></Operator.1></Operator></Devices></DeviceChain>"
      "</DeviceChain></MidiTrack></Tracks></LiveSet></Ableton>";
  auto set = parseAls(std::vector<uint8_t>(x.begin(), x.end()));
  REQUIRE(set.ok());
  REQUIRE(set->tracks.size() == 1);
  REQUIRE(set->tracks[0].devices.size() == 1);
  const AlsDevice& d = set->tracks[0].devices[0];
  CHECK(d.param("Operator.1/UserHarmonics/0", 0.0) == 1.0);
  CHECK(d.param("Operator.1/UserHarmonics/4", 0.0) == 0.25);
  CHECK(d.params.count("Operator.1/UserHarmonics/1") == 0);
  CHECK(d.param("Operator.1/UserHarmonics/Normalize", 1.0) == 0.0);
}

TEST_CASE("als: what a mapped device loses is named — one line a kind with its tracks, a track once; at Live's defaults nothing") {
  std::map<std::string, double> rest{{"Globals/Tone", 0.699999988}, {"Globals/PitchBendRange", 2.0}, {"Operator.0/Retrigger", 1.0},
                                     {"Operator.0/Volume", 1.0},   {"Operator.1/Feedback", 40.0},   {"Lfo/LfoAmount", 0.1}};
  for (const char* e : {"Operator.0/Envelope/", "Operator.1/Envelope/"}) {
    const std::string at = e;
    rest[at + "AttackSlope"] = 0.0, rest[at + "DecaySlope"] = 1.0, rest[at + "ReleaseSlope"] = 1.0, rest[at + "SustainLevel"] = 1.0;
  }
  CHECK(OneTrack({alsDevice("Operator", rest)}, AlsTrack::Kind::Midi).rep.notes_.empty());  // (B, with its feedback, is silent)

  std::map<std::string, double> off = rest;
  off["Globals/Tone"] = 0.2, off["Globals/PitchBendRange"] = 5.0, off["Operator.0/Envelope/DecaySlope"] = 0.25;
  off["Operator.0/Envelope/AttackSlope"] = 0.5, off["Operator.1/Envelope/ReleaseSlope"] = 0.0, off["MidiCtrl/Routed"] = 1.0, off["Filter/OnOff"] = 1.0;
  AlsDevice op = alsDevice("Operator", off);
  const std::vector<AlsPoint> points{{0.0, 0.0}, {4.0, 1.0}};
  op.automation["Filter/Slope"] = points;        // nothing of ours follows it
  op.automation["Operator.0/Volume"] = points;   // this one does
  op.automation["Operator.1/Tune/Fine"] = points;  // of an oscillator that is silent
  op.automation["Globals/Tone"] = points;        // named already
  op.macroMaps["Filter/Morph"] = AlsMacroMap{0, 0.0, 1.0};
  const OneTrack t({op}, AlsTrack::Kind::Midi);
  CHECK(t.rep.notes_ == std::vector<std::string>{
                            "Operator: Tone away from its default not imported (T)",
                            "Operator: a macro on Filter/Morph not imported (T)",
                            "Operator: automation of Filter/Slope not imported (T)",
                            "Operator: envelope slopes away from their default not imported (T)",
                            "Operator: the device's own pitch-bend range not imported (T)",
                            "Operator: the modulation by key, velocity and controllers of its MIDI page not imported (T)"});

  // Two devices of one track: the track once. An LFO and an envelope that move nothing lose nothing.
  const AlsDevice loud = alsDevice("AutoFilter2", {{"Output", 0.5}, {"Lfo_Morph", 0.5}, {"Envelope_HoldOn", 1.0}});
  CHECK(OneTrack({loud, loud}).rep.notes_ == std::vector<std::string>{"Auto Filter: the output's gain not imported (T)"});
  const OneTrack f({alsDevice("AutoFilter2", {{"Lfo_Amount", 0.5}, {"Lfo_Morph", 0.5}, {"Envelope_Amount", 0.5}, {"Envelope_HoldOn", 1.0},
                                              {"InternalSideChainGain", 2.0}, {"SideChainListen", 1.0}})});
  CHECK(f.rep.notes_ == std::vector<std::string>{"Auto Filter: listening to the sidechain not imported (T)",
                                                 "Auto Filter: the LFO's morph not imported (T)",
                                                 "Auto Filter: the envelope's hold not imported (T)",
                                                 "Auto Filter: the gain of what the envelope follows not imported (T)"});
}

// ---- Wavetable ----------------------------------------------------------------------------------------------------

namespace {

const Device* engineIn(const OneTrack& t, DeviceId group, std::string_view type) {  // the engine `type` directly in `group`
  for (const DevicePtr& d : t.track().devices)
    if (d->group == group && isMetaDevice(*d) && metaDeviceType(*d) == type) return d.get();
  FAIL("no " << std::string(type));
  return nullptr;
}
double engineUnits(const Device& engine, const char* param) {
  const pq::meta::Type& type = *pq::meta::findType(metaDeviceType(engine));
  const auto i = static_cast<size_t>(type.paramIndex(param));
  return pq::dsp::evalCurveUnits(metaParamCurve(engine, "", type, i), metaParamPosition(engine, "", type, i));
}
bool has(const OneTrack& t, DeviceId root, std::string_view name) {
  return std::any_of(t.track().devices.begin(), t.track().devices.end(),
                     [&](const DevicePtr& d) { return d->group == root && d->name == name; });
}

}  // namespace

TEST_CASE("als: Wavetable — table position, warp and fold, pitch, unison as lanes merged before the filter, amp envelope, voices; "
          "what is not ours is named") {
  const OneTrack t({alsDevice("InstrumentVector",
                              {{"Voice_Oscillator1_On", 1.0}, {"Voice_Oscillator1_Pitch_Transpose", 12.0}, {"Voice_Oscillator1_Pitch_Detune", -0.25},
                               {"Voice_Oscillator1_Wavetables_WavePosition", 0.4}, {"Voice_Oscillator1_Effects_EffectMode", 3.0},
                               {"Voice_Oscillator1_Effects_Effect1", -0.5}, {"Voice_Oscillator1_Effects_Effect2", 0.6},
                               {"Voice_Unison_Mode", 3.0}, {"Voice_Unison_VoiceCount", 3.0}, {"Voice_Unison_Amount", 0.2},
                               {"Voice_Filter1_On", 1.0}, {"Voice_Filter1_Type", 0.0}, {"Voice_Filter1_Slope", 1.0},
                               {"Voice_Filter1_Frequency", 1200.0}, {"Voice_Modulators_AmpEnvelope_Times_Attack", 0.02},
                               {"Voice_Modulators_AmpEnvelope_Times_Decay", 0.3}, {"Voice_Modulators_AmpEnvelope_Times_Release", 0.7},
                               {"Voice_Modulators_AmpEnvelope_Slopes_Decay", 0.9}, {"Voice_Modulators_AmpEnvelope_Sustain", 0.25},
                               {"Volume", 0.5}, {"MonoPoly", 1.0}, {"PolyVoices", 3.0}, {"Matrix/Amp/5", 0.5}, {"Matrix/Osc 1 Pos/9", 1.0},
                               {"Matrix/Filter 1 Freq/1", 0.3}, {"Matrix/Osc 2 Pos/3", 0.4}})},
                   AlsTrack::Kind::Midi);
  REQUIRE(t.tops().size() == 1);
  const DeviceId m = t.tops()[0]->id;
  CHECK(t.rep.devices == 1);
  CHECK(t.rep.missingInstruments.empty());
  CHECK(t.units(block(t, m, "Osc"), "Pitch") == doctest::Approx(1175.0).epsilon(1e-4));
  const Device& wave = *engineIn(t, block(t, m, "Wavetable"), "wavetable");
  CHECK(engineUnits(wave, "position") == doctest::Approx(0.4).epsilon(1e-3));
  CHECK(engineUnits(wave, "warp") == doctest::Approx(-0.5).epsilon(1e-3));
  CHECK(engineUnits(wave, "fold") == doctest::Approx(0.2).epsilon(1e-3));
  // The unison: three lanes, only through the oscillator.
  CHECK(t.units(m, "Unison") == doctest::Approx(10.0).epsilon(1e-3));  // cents to each side
  const DeviceId merge = block(t, m, "Merge"), filter = block(t, m, "Filter 1");
  CHECK(wired(t, block(t, m, "x detune"), block(t, m, "Osc")));
  CHECK_FALSE(wired(t, m, block(t, m, "Osc")));
  CHECK(wired(t, block(t, m, "Wavetable"), merge));
  CHECK(wired(t, merge, filter));
  CHECK(wired(t, filter, block(t, m, "x velocity")));
  CHECK(wired(t, block(t, m, "x velocity"), block(t, m, "Envelope")));
  CHECK_FALSE(wired(t, block(t, m, "Wavetable"), block(t, m, "Envelope")));
  for (const DevicePtr& d : t.track().devices)
    if (d->id == merge) {
      REQUIRE(d->setting(kLaneCountSetting) != nullptr);
      CHECK(d->setting(kLaneCountSetting)->value == 3.0);
    }
  CHECK(t.units(filter, "Frequency") == doctest::Approx(1200.0).epsilon(1e-3));
  CHECK(t.units(filter, "Stages") == doctest::Approx(2.0));
  const Device& env = *engineIn(t, block(t, m, "Envelope"), "envelope");
  CHECK(engineUnits(env, "attack") == doctest::Approx(0.02).epsilon(1e-3));
  CHECK(engineUnits(env, "decay") == doctest::Approx(0.3).epsilon(1e-3));
  CHECK(engineUnits(env, "sustain") == doctest::Approx(0.25).epsilon(1e-3));
  CHECK(engineUnits(env, "release") == doctest::Approx(0.7).epsilon(1e-3));
  CHECK(engineUnits(env, "amount") == doctest::Approx(0.5).epsilon(1e-3));
  CHECK(groupPolyphony(*t.tops()[0]).voices == 5);
  // (Oscillator 2 is off: what would move it is no loss.)
  CHECK(t.rep.notes_ == std::vector<std::string>{
                            "Wavetable: envelope slopes away from their default not imported (T)",
                            "Wavetable: the modulation Env 2 to Filter 1 Freq not imported (T)",
                            "Wavetable: the unison mode Noise (as much detune, held still, instead) not imported (T)",
                            "Wavetable: what its matrix gives pitch bend, pressure, mod wheel and slide not imported (T)"});
}

TEST_CASE("als: Wavetable — two oscillators panned, the LFOs on their positions, the sub, filters side by side; an open low pass is not "
          "made; another table is named") {
  AlsDevice d = alsDevice("InstrumentVector",
                          {{"Voice_Oscillator1_Pan", -1.0}, {"Voice_Oscillator2_On", 1.0}, {"Voice_Oscillator2_Pan", 0.5}, {"Voice_Oscillator2_Gain", 0.7},
                           {"Voice_Oscillator2_Pitch_Transpose", -24.0}, {"Voice_SubOscillator_On", 1.0}, {"Voice_SubOscillator_Transpose", 2.0},
                           {"Voice_Filter1_Frequency", 20479.9}, {"Matrix/Osc 1 Pos/3", 0.25}, {"Matrix/Osc 2 Pos/3", -0.5},
                           {"Voice_Modulators_Lfo1_Time_Rate", 0.4}, {"Voice_Modulators_Lfo1_Shape_Type", 2.0}});
  d.tables = {"Basic Shapes", "Sines 9"};
  const OneTrack t({d}, AlsTrack::Kind::Midi);
  REQUIRE(t.tops().size() == 1);
  const DeviceId m = t.tops()[0]->id;
  CHECK_FALSE(has(t, m, "Filter 1"));
  CHECK_FALSE(has(t, m, "Filter 2"));
  CHECK_FALSE(has(t, m, "Merge"));  // (no unison: a stereo pair at most)
  CHECK(t.units(m, "Osc 2 Level") == doctest::Approx(0.7).epsilon(1e-3));
  CHECK(t.units(block(t, m, "Osc 2"), "Pitch") == doctest::Approx(-2400.0).epsilon(1e-4));
  CHECK(t.units(block(t, m, "Sub"), "Pitch") == doctest::Approx(-2400.0).epsilon(1e-4));
  for (const char* x : {"x pan 1", "x pan 2", "x sub level"}) CHECK(wired(t, block(t, m, x), block(t, m, "Envelope")));
  // One LFO, both positions, each by its own amount.
  const DeviceId lfo = block(t, m, "LFO 1 Shape");
  CHECK(t.units(block(t, m, "LFO 1"), "Frequency") == doctest::Approx(0.4).epsilon(1e-3));
  const DeviceId w1 = engineIn(t, block(t, m, "Wavetable"), "wavetable")->id, w2 = engineIn(t, block(t, m, "Wavetable 2"), "wavetable")->id;
  double by1 = 0.0, by2 = 0.0;
  for (const Wire& w : wiresOf(t.f.doc())) {
    if (w.from == lfo && w.to == w1 && w.param == "position") by1 = w.amount;
    if (w.from == lfo && w.to == w2 && w.param == "position") by2 = w.amount;
  }
  CHECK(by1 == doctest::Approx(0.25));
  CHECK(by2 == doctest::Approx(-0.5));
  CHECK(t.rep.notes_ == std::vector<std::string>{"Wavetable: the table Sines 9 (our Soft Build instead) not imported (T)"});

  const OneTrack both({alsDevice("InstrumentVector", {{"Voice_Global_FilterRouting", 1.0}, {"Voice_Filter1_Frequency", 500.0}, {"Voice_Filter2_On", 1.0},
                                                      {"Voice_Filter2_Type", 1.0}, {"Voice_Filter2_Frequency", 4000.0}})},
                      AlsTrack::Kind::Midi);
  const DeviceId b = both.tops().at(0)->id;
  for (const char* x : {"Filter 1", "Filter 2"}) {
    CHECK(wired(both, block(both, b, "Wavetable"), block(both, b, x)));
    CHECK(wired(both, block(both, b, x), block(both, b, "Envelope")));
  }
  CHECK(both.units(block(both, b, "Filter 2"), "Type") == doctest::Approx(1.0));
  CHECK(both.rep.notes_.empty());
}

TEST_CASE("als: Wavetable — its tables' names, its menus and its modulation matrix are read from the set") {
  const std::string x =
      "<?xml version=\"1.0\" encoding=\"UTF-8\"?><Ableton Creator=\"Ableton Live 12.2.7\"><LiveSet><Tracks><MidiTrack Id=\"2\"><DeviceChain>"
      "<DeviceChain><Devices><InstrumentVector Id=\"0\"><ModulationConnections><ModulationConnectionsForInstrumentVector Id=\"0\">"
      "<TargetName Value=\"Osc 1 Pos\" /><ModulationAmounts.0 Value=\"0\" /><ModulationAmounts.3 Value=\"0.125\" />"
      "</ModulationConnectionsForInstrumentVector></ModulationConnections><SpriteName1 Value=\"Some Table\" /><SpriteName2 Value=\"Basic Shapes\" />"
      "<Voice_Unison_Mode Value=\"1\" /><Voice_Unison_VoiceCount Value=\"4\" /></InstrumentVector></Devices></DeviceChain>"
      "</DeviceChain></MidiTrack></Tracks></LiveSet></Ableton>";
  auto set = parseAls(std::vector<uint8_t>(x.begin(), x.end()));
  REQUIRE(set.ok());
  REQUIRE(set->tracks.at(0).devices.size() == 1);
  const AlsDevice& d = set->tracks[0].devices[0];
  CHECK(d.tables[0] == "Some Table");
  CHECK(d.tables[1] == "Basic Shapes");
  CHECK(d.param("Voice_Unison_VoiceCount", 0.0) == 4.0);
  CHECK(d.param("Matrix/Osc 1 Pos/3", 0.0) == 0.125);
  CHECK(d.params.count("Matrix/Osc 1 Pos/0") == 0);
}

// ---- sidechains ----------------------------------------------------------------------------------------------------

TEST_CASE("als: a sidechain's source is read from its Target; none, or a sidechain that is off, is no source") {
  auto read = [](const std::string& on, const std::string& target) {
    const std::string x = "<?xml version=\"1.0\" encoding=\"UTF-8\"?><Ableton Creator=\"Ableton Live 12.2.7\"><LiveSet><Tracks><AudioTrack Id=\"2\">"
                          "<DeviceChain><DeviceChain><Devices><Compressor2 Id=\"0\"><SideChain><OnOff><Manual Value=\"" + on +
                          "\" /></OnOff><RoutedInput><Routable><Target Value=\"" + target +
                          "\" /><UpperDisplayString Value=\"Kick\" /></Routable></RoutedInput></SideChain></Compressor2></Devices></DeviceChain>"
                          "</DeviceChain></AudioTrack></Tracks></LiveSet></Ableton>";
    auto set = parseAls(std::vector<uint8_t>(x.begin(), x.end()));
    REQUIRE(set.ok());
    REQUIRE(set->tracks.at(0).devices.size() == 1);
    return set->tracks[0].devices[0];
  };
  const AlsDevice post = read("true", "AudioIn/Track.17/PostFxOut");
  CHECK(post.sidechainTrack == 17);
  CHECK_FALSE(post.sidechainPreFx);
  CHECK(post.sidechainName == "Kick");
  CHECK(read("true", "AudioIn/Track.17/PreFxOut").sidechainPreFx);
  CHECK(read("false", "AudioIn/Track.17/PostFxOut").sidechainTrack == -1);
  CHECK(read("true", "AudioIn/None").sidechainTrack == -1);
}

TEST_CASE("als: sidechains — cables from the source tracks (one that comes later too), after their devices or before them, with "
          "gain, mix and EQ; what has no source is named") {
  auto keyed = [](const char* device, int32_t from, bool pre, std::string name) {
    AlsDevice d = alsDevice(device, {{"SideChain/OnOff", 1.0}, {"SideChain/RoutedInput/Volume", 2.0}, {"SideChain/DryWet", 0.5},
                                     {"SideChainEq_On", 1.0}, {"SideChainEq_Mode", 5.0}, {"SideChainEq_Freq", 160.0}});
    d.sidechainTrack = from;
    d.sidechainPreFx = pre;
    d.sidechainName = std::move(name);
    return d;
  };
  AlsSet set;
  auto track = [&](int32_t id, const char* name, AlsTrack::Kind kind, std::vector<AlsDevice> devices) {
    AlsTrack t;
    t.kind = kind, t.id = id, t.name = name, t.devices = std::move(devices);
    set.tracks.push_back(std::move(t));
  };
  using K = AlsTrack::Kind;
  track(1, "Pad", K::Audio, {keyed("Compressor2", 5, false, "Kick"), keyed("Compressor2", 5, true, "Kick"), keyed("AutoFilter2", 5, false, "Old name")});
  track(5, "Kick", K::Audio, {alsDevice("StereoGain")});
  track(6, "Keys", K::Midi, {});
  track(7, "Lost", K::Audio, {keyed("Compressor2", 6, false, "Keys"), keyed("Compressor2", 99, false, "Gone")});
  Fixture f;
  ops::AlsImportOptions opt;
  opt.replaceProject = true;
  ops::AlsImportReport rep;
  auto e = ops::importAls(f.doc(), f.store.ids(), set, opt, &rep);
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? "" : e.error().message));
  commit(f.store, e);
  CHECK(rep.sidechains == 3);
  CHECK(rep.notes_.size() == 3);  // the menu's other name, no sound, no such track
  const Track& pad = *named(f.doc(), "Pad");
  const Track& kick = *named(f.doc(), "Kick");
  const Track& lost = *named(f.doc(), "Lost");
  std::vector<const Device*> tops;
  const Device* gain0 = nullptr;  // the Kick's Utility
  for (const DevicePtr& d : kick.devices)
    if (!d->group.valid()) gain0 = d.get();
  REQUIRE(gain0 != nullptr);
  for (const DevicePtr& d : pad.devices)
    if (!d->group.valid()) tops.push_back(d.get());
  REQUIRE(tops.size() == 3);
  auto inside = [](const Track& t, DeviceId root, const auto& pick) -> const Device* {
    for (const DevicePtr& d : t.devices)
      if (groupContains(t.devices, root, d->id) && pick(*d)) return d.get();
    return nullptr;
  };
  for (size_t i = 0; i < 3; ++i) {
    CAPTURE(i);
    const Device* section = inside(pad, tops[i]->id, [](const Device& d) { return isGroupDevice(d) && d.name == "Sidechain"; });
    const Device* on = inside(pad, tops[i]->id, [](const Device& d) { return isValueDevice(d) && d.name == "Sidechain"; });
    REQUIRE(section != nullptr);
    REQUIRE(on != nullptr);
    CHECK(valueBlockUnits(*on) == 1.0);
    size_t cables = 0;
    for (const Wire& w : wiresOf(f.doc())) {
      if (w.to != section->id || w.param == kGroupOutPort) continue;
      ++cables;
      CHECK((i == 1 ? w.noteSource == kick.id : w.from == gain0->id));  // (Pre FX: the track's own signal)
    }
    CHECK(cables == 1);
    const Device* gain = inside(pad, section->id, [&](const Device& d) { return d.group == section->id && d.name == "Gain"; });
    const Device* eqOn = inside(pad, section->id, [](const Device& d) { return d.name == "EQ On"; });
    const Device* hz = inside(pad, section->id, [](const Device& d) { return isValueDevice(d) && d.name == "Frequency"; });
    REQUIRE(gain != nullptr);
    REQUIRE(eqOn != nullptr);
    REQUIRE(hz != nullptr);
    CHECK(valueBlockUnits(*gain) == doctest::Approx(20.0 * std::log10(2.0)).epsilon(1e-3));
    CHECK(valueBlockUnits(*eqOn) == 1.0);
    CHECK(valueBlockUnits(*hz) == doctest::Approx(160.0).epsilon(1e-3));
    const Device* mix = inside(pad, tops[i]->id, [&](const Device& d) {
      return isValueDevice(d) && d.name == "Mix" && d.group == on->group && !isGroupMixBlock(d);
    });
    REQUIRE(mix != nullptr);
    CHECK(valueBlockUnits(*mix) == doctest::Approx(0.5).epsilon(1e-3));
  }
  for (const DevicePtr& d : lost.devices)  // no cable: the switches stay off
    if (isValueDevice(*d) && d->name == "Sidechain") CHECK(valueBlockUnits(*d) == 0.0);
}

// ---- a missing plug-in on a return -----------------------------------------------------------------------------------

TEST_CASE("als: a missing plug-in that was all wet passes nothing on a return, and is named; mixed, switched off or on a track it is as "
          "before") {
  auto plugin = [](const char* format, std::optional<double> wet, bool on = true) {
    AlsDevice d = alsDevice("PluginDevice", {}, on);
    d.pluginFormat = format;
    d.pluginName = "Some Hall";
    if (d.pluginFormat == "vst3") d.pluginUid = "0123456789ABCDEF0123456789ABCDEF";
    d.pluginWet = wet;
    return d;
  };
  struct Got {
    size_t tops = 0, muted = 0, notes = 0;
  };
  auto on = [](AlsTrack::Kind kind, const AlsDevice& d) {
    AlsSet set;
    AlsTrack t;
    t.kind = kind, t.id = 3, t.name = "Hall", t.devices = {d};
    set.tracks.push_back(std::move(t));
    Fixture f;
    ops::AlsImportOptions opt;
    opt.replaceProject = true;
    ops::AlsImportReport rep;
    auto e = ops::importAls(f.doc(), f.store.ids(), set, opt, &rep);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? "" : e.error().message));
    commit(f.store, e);
    Got g;
    const Track& hall = *named(f.doc(), "Hall");
    for (const DevicePtr& x : hall.devices) {
      if (!x->group.valid()) ++g.tops;
      if (isValueDevice(*x) && x->name == "Mute" && valueBlockUnits(*x) == 1.0) {
        ++g.muted;
        CHECK(findDevice(f.doc(), x->group).device->name == "Some Hall (missing)");
      }
    }
    g.notes = rep.notes_.size();
    return g;
  };
  using K = AlsTrack::Kind;
  const Got vst2 = on(K::Return, plugin("vst2", 1.0));
  CHECK(vst2.tops == 1);
  CHECK(vst2.muted == 1);
  CHECK(vst2.notes == 1);
  const Got vst3 = on(K::Return, plugin("vst3", 1.0));
  CHECK(vst3.tops == 2);  // the placeholder, then the muted Utility
  CHECK(vst3.muted == 1);
  CHECK(on(K::Return, plugin("vst2", 0.5)).muted == 0);
  CHECK(on(K::Return, plugin("vst2", std::nullopt)).muted == 0);
  CHECK(on(K::Return, plugin("vst2", 1.0, false)).muted == 0);
  CHECK(on(K::Audio, plugin("vst2", 1.0)).muted == 0);
}

TEST_CASE("als: a plug-in's dry / wet is read from its parameter list, the least of it where it is automated") {
  auto wet = [](const std::string& name, const std::string& value) {
    const std::string x = "<?xml version=\"1.0\" encoding=\"UTF-8\"?><Ableton Creator=\"Ableton Live 12.2.7\"><LiveSet><Tracks><ReturnTrack Id=\"2\">"
                          "<DeviceChain><DeviceChain><Devices><PluginDevice Id=\"0\"><PluginDesc><VstPluginInfo Id=\"0\"><PlugName Value=\"Some Hall\" />"
                          "</VstPluginInfo></PluginDesc><ParameterList><PluginFloatParameter Id=\"0\"><ParameterName Value=\"Size\" /><ParameterId Value=\"0\" />"
                          "<ParameterValue><Manual Value=\"0.2\" /></ParameterValue></PluginFloatParameter><PluginFloatParameter Id=\"1\"><ParameterName Value=\"" +
                          name + "\" /><ParameterId Value=\"1\" /><ParameterValue>" + value + "</ParameterValue></PluginFloatParameter></ParameterList></PluginDevice>"
                          "</Devices></DeviceChain></DeviceChain></ReturnTrack></Tracks></LiveSet></Ableton>";
    auto set = parseAls(std::vector<uint8_t>(x.begin(), x.end()));
    REQUIRE(set.ok());
    REQUIRE(set->tracks.at(0).devices.size() == 1);
    return set->tracks[0].devices[0].pluginWet;
  };
  CHECK(wet("Mix", "<Manual Value=\"1\" />") == std::optional<double>(1.0));
  CHECK(wet("Dry/Wet", "<Manual Value=\"0.4\" />") == std::optional<double>(0.4));
  CHECK(wet("Decay", "<Manual Value=\"1\" />") == std::nullopt);
  CHECK(wet("WET", "<Manual Value=\"1\" /><ArrangerAutomation><Events><FloatEvent Id=\"0\" Time=\"0\" Value=\"1\" />"
                   "<FloatEvent Id=\"1\" Time=\"4\" Value=\"0.3\" /></Events></ArrangerAutomation>") == std::optional<double>(0.3));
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

// ---- audit 12-25 -----------------------------------------------------------------------------------------------------

namespace {

AlsTrack alsTrack(int32_t id, std::string name, AlsTrack::Kind kind, std::vector<AlsDevice> devices = {}) {
  AlsTrack t;
  t.kind = kind;
  t.id = id;
  t.name = std::move(name);
  t.devices = std::move(devices);
  return t;
}
// A Drum Rack of these pads, on the keys from 36 up.
AlsDevice alsDrumRack(std::vector<std::vector<AlsDevice>> pads) {
  AlsDevice d = alsRack("DrumGroupDevice", std::move(pads));
  int32_t key = 36;
  for (AlsChain& c : d.chains) c.key = key++;
  return d;
}

}  // namespace

TEST_CASE("als: the sidechain of an effect on a drum pad is connected, however many pads come after it") {
  AlsDevice comp = alsDevice("Compressor2", {{"SideChain/OnOff", 1.0}});
  comp.sidechainTrack = 5;
  comp.sidechainName = "Kick";
  AlsSet set;
  std::vector<std::vector<AlsDevice>> pads{{alsDevice("OriginalSimpler"), comp}};
  for (int i = 0; i < 4; ++i) pads.push_back({alsDevice("OriginalSimpler"), alsDevice("Saturator")});
  pads.push_back({alsRack("InstrumentGroupDevice", {{alsDevice("OriginalSimpler"), comp}})});  // (out of a rack of one chain)
  set.tracks.push_back(alsTrack(1, "Drums", AlsTrack::Kind::Midi, {alsDrumRack(std::move(pads))}));
  set.tracks.push_back(alsTrack(5, "Kick", AlsTrack::Kind::Audio, {alsDevice("StereoGain")}));
  Fixture f;
  ops::AlsImportOptions opt;
  opt.replaceProject = true;
  ops::AlsImportReport rep;
  auto e = ops::importAls(f.doc(), f.store.ids(), set, opt, &rep);
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? "" : e.error().message));
  commit(f.store, e);
  for (const std::string& n : rep.notes_) {
    CAPTURE(n);
    CHECK(n.find("sidechain") == std::string::npos);
  }
  CHECK(rep.sidechains == 2);
  const Track& drums = *named(f.doc(), "Drums");
  const Track& kick = *named(f.doc(), "Kick");
  size_t cables = 0;
  for (const Wire& w : wiresOf(f.doc()))
    if (w.from.valid() && kick.deviceIndex(w.from) >= 0 && drums.deviceIndex(w.to) >= 0) ++cables;
  CHECK(cables == 2);
}

TEST_CASE("als: a return switched to Pre in Live takes every send before the fader; a return's own sends are named as left out") {
  const std::vector<uint8_t> bytes = readBytes(fixture());
  const std::string plain(bytes.begin(), bytes.end());
  const auto read = [&](const std::string& pre) {
    std::string xml = plain;
    const size_t at = xml.find("</Tracks>");
    REQUIRE(at != std::string::npos);
    xml.insert(at + std::string("</Tracks>").size(), pre);
    auto set = parseAls(std::vector<uint8_t>(xml.begin(), xml.end()));
    REQUIRE_MESSAGE(set.ok(), (set.ok() ? "" : set.error().message));
    return *set;
  };
  CHECK(read("").sendsPre.empty());
  CHECK((read("<SendsPre><SendPreBool Id=\"0\" Value=\"false\" /></SendsPre>").sendsPre == std::vector<bool>{false}));
  AlsSet set = read("<SendsPre><SendPreBool Id=\"0\" Value=\"true\" /></SendsPre>");
  REQUIRE((set.sendsPre == std::vector<bool>{true}));
  // A second return, after the fader; the first one sends to it, the second one's send is all the way down.
  for (AlsTrack& t : set.tracks) t.sends = {0.5, 0.25};
  set.tracks.push_back(alsTrack(90, "B-Echo", AlsTrack::Kind::Return));
  set.tracks.back().sends = {0.0003162277571, 0.0003162277571};
  set.sendsPre.push_back(false);
  Fixture f;
  ops::AlsImportOptions opt;
  opt.replaceProject = true;
  ops::AlsImportReport rep;
  auto e = ops::importAls(f.doc(), f.store.ids(), set, opt, &rep);
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? "" : e.error().message));
  commit(f.store, e);
  const Project& p = f.doc();
  REQUIRE(p.returns.size() == 2);
  CHECK(ops::returnSendsPreFader(p, p.returns[0]->id));
  CHECK_FALSE(ops::returnSendsPreFader(p, p.returns[1]->id));
  size_t sends = 0;
  for (const Send& s : named(p, "Keys")->mixer.sends) {
    ++sends;
    CHECK(s.preFader == (s.target == p.returns[0]->id));
    CHECK(s.levelDb == doctest::Approx(s.preFader ? -6.0206 : -12.0412).epsilon(1e-3));
  }
  CHECK(sends == 2);
  std::vector<std::string> left;
  for (const std::string& n : rep.notes_)
    if (n.find("sends to other returns") != std::string::npos) left.push_back(n);
  CHECK(left == std::vector<std::string>{"A-Verb: its sends to other returns not imported"});
}

TEST_CASE("als: a device that fails takes back the samples it added and the losses it named; the next one with them has them") {
  const fs::path dir = fs::temp_directory_path() / "pq_doc_als_rollback";
  std::error_code ec;
  fs::remove_all(dir, ec);
  writeWav(dir / "Samples" / "Imported" / "hit.wav", 4800, 48000);
  const auto simpler = [](bool broken) {
    AlsDevice d = alsDevice("OriginalSimpler", {{"Globals/PlaybackMode", broken ? 2.0 : 0.0}});
    AlsSamplePart part;
    part.relativePath = "Samples/Imported/hit.wav";
    if (broken) part.slices = {-1.0};  // (no such slice: the pad is refused, and the Drum Rack with it)
    d.parts.push_back(part);
    return d;
  };
  const AlsDevice loud = alsDevice("AutoFilter2", {{"Output", 0.5}});
  AlsSet set;
  set.tracks.push_back(alsTrack(1, "Broken", AlsTrack::Kind::Midi, {alsDrumRack({{simpler(false), loud, loud}, {simpler(true)}})}));
  set.tracks.push_back(alsTrack(2, "Whole", AlsTrack::Kind::Midi, {alsDrumRack({{simpler(false), loud}})}));
  Fixture f;
  ops::AlsImportOptions opt;
  opt.replaceProject = true;
  opt.alsDir = pq::utf8Of(dir);
  opt.probe = probeWav;
  ops::AlsImportReport rep;
  const size_t before = samplesOf(f.doc()).size();
  auto e = ops::importAls(f.doc(), f.store.ids(), set, opt, &rep);
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? "" : e.error().message));
  commit(f.store, e);
  CHECK(drumKits(f.doc(), *named(f.doc(), "Broken")).empty());
  size_t failed = 0;
  std::vector<std::string> lost;
  for (const std::string& n : rep.notes_) {
    if (n.starts_with("DrumGroupDevice was not imported")) ++failed;
    if (n.starts_with("Auto Filter")) lost.push_back(n);
  }
  CHECK(failed == 1);
  CHECK(lost == std::vector<std::string>{"Auto Filter: the output's gain not imported (Whole)"});
  CHECK(samplesOf(f.doc()).size() == before + 1);
  const std::vector<DrumKit> kits = drumKits(f.doc(), *named(f.doc(), "Whole"));
  REQUIRE(kits.size() == 1);
  size_t filled = 0;
  for (const DrumPad& pad : kits[0].pads) {
    if (pad.sample == 0) continue;
    ++filled;
    CHECK(findSample(f.doc(), SampleId{pad.sample}) != nullptr);
  }
  CHECK(filled == 1);
}

TEST_CASE("als: the effects of a rack's chains do not each walk the project for its voice contexts") {
  for (const AlsTrack::Kind kind : {AlsTrack::Kind::Audio, AlsTrack::Kind::Midi}) {
    CAPTURE(kind == AlsTrack::Kind::Midi);
    const auto walks = [&](size_t effects) {
      const std::vector<AlsDevice> chain(effects, alsDevice("StereoGain", {{"Gain", 0.5}}));
      std::vector<AlsDevice> devices;
      if (kind == AlsTrack::Kind::Midi) devices.push_back(alsDevice("Operator"));
      devices.push_back(alsRack("AudioEffectGroupDevice", {chain, chain}));
      AlsSet set;
      set.tracks.push_back(alsTrack(1, "T", kind, std::move(devices)));
      Fixture f;
      ops::AlsImportOptions opt;
      opt.replaceProject = true;
      ops::AlsImportReport rep;
      const uint64_t from = voiceContextWalks();
      auto e = ops::importAls(f.doc(), f.store.ids(), set, opt, &rep);
      const uint64_t made = voiceContextWalks() - from;
      REQUIRE_MESSAGE(e.ok(), (e.ok() ? "" : e.error().message));
      CHECK(rep.devices == 2 * effects + (kind == AlsTrack::Kind::Midi ? 2 : 1));
      return made;
    };
    CHECK(walks(3) == walks(12));
  }
}
