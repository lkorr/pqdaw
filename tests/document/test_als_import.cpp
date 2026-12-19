// AL.1: Ableton Live Sets (pq/document/als_import.h) — the hand-written set tests/document/fixtures/als/small_set.xml,
// read plain and gzip'd (as Live writes it), then imported into the document fixture: replacing the project (File →
// Import Ableton Set) and appended after its tracks (a drop), each one undo step.

#include <doctest/doctest.h>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include <zlib.h>

#include "edit_helpers.h"
#include "pq/core/file_io.h"
#include "pq/document/als_import.h"
#include "pq/document/modules.h"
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
  // Three bands on (the third was off in Live): HP 12 dB at 80 Hz, a bell at 500 Hz +3 dB Q 2, LP 48 dB at 12 kHz.
  std::vector<const Device*> bands;
  for (const DevicePtr& d : keys.devices)
    if (d->name.rfind("Band", 0) == 0 && isGroupDevice(*d) && groupContains(keys.devices, eqs[0]->id, d->id)) bands.push_back(d.get());
  REQUIRE(bands.size() == 3);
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
  CHECK(u(3, "Dry/Wet") == doctest::Approx(0.8).epsilon(1e-3));
  CHECK(u(4, "Type") == doctest::Approx(1.0));
  CHECK(u(4, "Frequency") == doctest::Approx(440.0).epsilon(1e-3));
  CHECK(u(4, "LFO Amount") == doctest::Approx(0.5).epsilon(1e-3));
  CHECK(u(4, "Rate") == doctest::Approx(2.0).epsilon(1e-3));
  CHECK(u(5, "Amount") == doctest::Approx(0.75).epsilon(1e-3));
  CHECK(u(5, "Rate") == doctest::Approx(3.0).epsilon(1e-3));
  CHECK(u(5, "Stereo Phase") == doctest::Approx(0.25).epsilon(1e-3));
  CHECK(u(6, "Mode") == doctest::Approx(1.0));
  CHECK(u(6, "Amount") == doctest::Approx(0.3).epsilon(1e-3));
  CHECK(u(6, "Dry/Wet") == doctest::Approx(0.4).epsilon(1e-3));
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
