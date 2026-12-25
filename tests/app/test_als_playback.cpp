// An imported Live Set (pq/document/als_import.h) as it SOUNDS, through the whole link (dynamics_fixture.h render):
//   EQ Eight     its bands are in the chain that plays: a low cut far above the note silences a Stereo EQ and an M/S one's
//                Mid, and leaves a centred note alone in the Side
//   switched off an Audio Effect Rack of one and of several chains, one inside a chain, a Delay: the input once
//   instruments  one that was not imported leaves its track silent
//   pitch out    in a set tuned to 15 equal steps a plug-in off Live's tuning gets the keys of the set, one on it the pitches
//   VST3 state   vst3StateBlob's bytes taken by the loader they are for (PluginInstance::loadState)
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "../plugins/plugin_test_util.h"
#include "../support/blocks.h"
#include "dynamics_fixture.h"
#include "pq/app/export_render.h"
#include "pq/app/plugin_pool.h"
#include "pq/app/project_link.h"
#include "pq/document/als_import.h"
#include "pq/engine/offline_render.h"
#include "pq/plugins/instance.h"

using namespace pq;
using namespace pq::doc;
using namespace dynamics_fixture;

namespace {

constexpr uint32_t kFrames = 9600;  // 200 ms of the held note

AlsDevice device(std::string name, std::map<std::string, double> params = {}, bool on = true) {
  AlsDevice d;
  d.name = std::move(name);
  d.params = std::move(params);
  d.on = on;
  return d;
}
AlsDevice rack(std::vector<std::vector<AlsDevice>> chains, bool on) {
  AlsDevice d = device("AudioEffectGroupDevice", {}, on);
  for (std::vector<AlsDevice>& c : chains) {
    AlsChain k;
    k.devices = std::move(c);
    d.chains.push_back(std::move(k));
  }
  return d;
}

// A set of one MIDI track with a held note (A3) and these devices, imported; with an Operator of ours before them when
// `synth` (an imported set has none).
golden::Channels play(std::vector<AlsDevice> devices, bool synth = true) {
  AlsSet set;
  AlsTrack t;
  t.kind = AlsTrack::Kind::Midi;
  t.id = 1;
  t.name = "T";
  AlsClip c;
  c.end = c.loopEnd = 8.0;
  AlsNote n;
  n.key = 57;
  n.duration = 8.0;
  c.notes.push_back(n);
  t.clips.push_back(std::move(c));
  t.devices = std::move(devices);
  set.tracks.push_back(std::move(t));
  DocumentStore store;
  store.setDeviceLibrary(&library());
  ops::AlsImportOptions opt;
  opt.replaceProject = true;
  test_blocks::dispatchEdit(store, ops::importAls(*store.current(), store.ids(), set, opt));
  if (synth) test_blocks::addModule(store, store.current()->tracks.at(0)->id, "operator", 0);
  return render(store.current(), kFrames);
}
double peak(const golden::Channels& a) { return std::max(peakOf(a[0], 0, a[0].size()), peakOf(a[1], 0, a[1].size())); }
// Its level once the note's start is over (a click there is above any cut).
double level(const golden::Channels& a) { return db(std::max(peakOf(a[0], a[0].size() / 2, a[0].size()), peakOf(a[1], a[1].size() / 2, a[1].size()))); }
double maxDiff(const golden::Channels& a, const golden::Channels& b) {
  double d = 0.0;
  for (size_t c = 0; c < a.size(); ++c)
    for (size_t i = 0; i < std::min(a[c].size(), b[c].size()); ++i) d = std::max(d, std::fabs(static_cast<double>(a[c][i]) - b[c][i]));
  return d;
}

// A 48 dB/oct low cut at 12 kHz on one side of an EQ Eight in `mode`.
AlsDevice cut(char side, double mode) {
  const std::string b = std::string("Bands.0/Parameter") + side + "/";
  return device("Eq8", {{"Mode", mode}, {b + "IsOn", 1.0}, {b + "Mode", 0.0}, {b + "Freq", 12000.0}, {b + "Q", 0.7071}});
}

}  // namespace

TEST_CASE("als playback: an imported EQ's bands are in the chain that sounds") {
  const golden::Channels dry = play({});
  const double loud = level(dry);
  REQUIRE(loud > -30.0);
  CHECK(level(play({cut('A', 0.0)})) < loud - 40.0);  // Stereo
  CHECK(level(play({cut('A', 2.0)})) < loud - 40.0);  // the Mid of a note in the centre: all of it
  CHECK(std::fabs(level(play({cut('B', 2.0)})) - loud) < 0.1);  // its Side: nothing
  CHECK(std::fabs(level(play({cut('B', 0.0)})) - loud) < 0.1);  // Live does not play B in Stereo
}

TEST_CASE("als playback: a rack or a Delay that is switched off in Live passes its input on once") {
  const golden::Channels dry = play({});
  REQUIRE(db(peak(dry)) > -30.0);
  const AlsDevice quiet = device("StereoGain", {{"Gain", 0.1}});
  const std::vector<AlsDevice> one{quiet};
  CHECK(maxDiff(play({rack({one}, true)}), dry) > 1e-3);  // (switched on it is heard)
  CHECK(maxDiff(play({rack({one}, false)}), dry) <= 1e-5);
  CHECK(maxDiff(play({rack({one, one}, false)}), dry) <= 1e-5);
  CHECK(maxDiff(play({rack({one, one, one}, false)}), dry) <= 1e-5);
  // Inside another's chain: as that rack sounds with nothing in it (its own chain volume rises over the render's first 25 ms).
  const golden::Channels around = play({rack({std::vector<AlsDevice>{}}, true)});
  CHECK(maxDiff(play({rack({{rack({one, one}, false)}}, true)}), around) <= 1e-5);
  CHECK(maxDiff(play({rack({{rack({one}, false)}}, true)}), around) <= 1e-5);
  CHECK(maxDiff(play({rack({{rack({one, one}, true)}}, true)}), around) > 1e-3);  // (switched on it is heard)
  double late = 0.0;
  for (size_t c = 0; c < dry.size(); ++c)
    for (size_t i = 2400; i < dry[c].size(); ++i) late = std::max(late, std::fabs(static_cast<double>(around[c][i]) - dry[c][i]));
  CHECK(late <= 1e-5);
  CHECK(maxDiff(play({device("Delay", {{"DryWet", 0.5}}, false)}), dry) <= 1e-5);
}

TEST_CASE("als playback: an instrument that was not imported leaves silence, with effects behind it and without") {
  CHECK(db(peak(play({device("Collision")}, false))) < -100.0);
  CHECK(db(peak(play({device("Collision"), device("StereoGain"), cut('A', 0.0)}, false))) < -100.0);
}

namespace {

// The amplitude of `hz` in the last `n` frames of `a`'s left channel (n: whole periods of it).
double toneAt(const golden::Channels& a, double hz, size_t n) {
  double re = 0.0, im = 0.0;
  const size_t from = a[0].size() - n;
  for (size_t i = 0; i < n; ++i) {
    const double x = 2.0 * 3.14159265358979323846 * hz * static_cast<double>(i) / kRate;
    re += a[0][from + i] * std::cos(x), im += a[0][from + i] * std::sin(x);
  }
  return 2.0 * std::hypot(re, im) / static_cast<double>(n);
}

}  // namespace

// The depth is Live's: measured on the previews of its own presets, a modulator at level 1 is +-4 pi radians. A sine of
// 220 Hz modulated by one of 660 Hz has its sidebands where nothing else is: each J_k(index).
TEST_CASE("als playback: Operator — a modulator's level is 4 pi of phase, Volume a linear gain, a velocity of 100 changes nothing") {
  constexpr size_t kPeriods = 2400;  // 11 periods of 220 Hz
  auto op = [](double modulator, double volume, double velocity) {
    std::map<std::string, double> p{{"Globals/Algorithm", 0.0}, {"Globals/Volume", volume}};
    for (const char* o : {"Operator.0/", "Operator.1/"}) {
      p[std::string(o) + "Envelope/AttackTime"] = 0.1;
      p[std::string(o) + "Envelope/SustainLevel"] = 1.0;
      p[std::string(o) + "VelScale"] = velocity;
    }
    p["Operator.0/Volume"] = 1.0, p["Operator.1/Volume"] = modulator, p["Operator.1/Tune/Coarse"] = 3.0;
    return device("Operator", p);
  };
  const golden::Channels plain = play({op(0.0, 0.5, 0.0)}, false);
  const double sine = toneAt(plain, 220.0, kPeriods);
  REQUIRE(sine > 0.05);
  CHECK(toneAt(plain, 880.0, kPeriods) < 1e-3 * sine);
  const golden::Channels fm = play({op(0.1, 0.5, 0.0)}, false);
  const double index = 0.1 * 4.0 * 3.14159265358979323846;
  CHECK(toneAt(fm, 220.0, kPeriods) / sine == doctest::Approx(std::cyl_bessel_j(0.0, index)).epsilon(0.02));
  CHECK(toneAt(fm, 880.0, kPeriods) / sine == doctest::Approx(std::cyl_bessel_j(1.0, index)).epsilon(0.02));
  CHECK(toneAt(fm, 1540.0, kPeriods) / sine == doctest::Approx(std::cyl_bessel_j(2.0, index)).epsilon(0.02));
  CHECK(toneAt(play({op(0.0, 0.25, 0.0)}, false), 220.0, kPeriods) / sine == doctest::Approx(0.5).epsilon(0.01));
  CHECK(maxDiff(play({op(0.1, 0.5, 50.0)}, false), fm) < 1e-4);
}

namespace {

// One side of `a` in both channels.
golden::Channels side(const golden::Channels& a, size_t channel) { return {a[channel], a[channel]}; }

}  // namespace

// Measured on Live's previews: Spread S % is a copy S / 10 cents down on the left and one as far up on the right; two
// voices of Classic unison are 100 cents x Amount apart, the lower on the left. (At 40 cents the two sides are 5.1 Hz apart
// at 220 Hz: over the last 2400 frames each one's own frequency is measured by the phase it turns by.)
TEST_CASE("als playback: Operator's Spread and a Wavetable's unison are two detuned copies, left and right") {
  auto hz = [](const golden::Channels& a) {  // the fundamental's frequency from its phase in two windows of whole periods of 220 Hz
    constexpr size_t kWindow = 2400;
    auto phase = [&](size_t from) {
      double re = 0.0, im = 0.0;
      for (size_t i = 0; i < kWindow; ++i) {
        const double w = 2.0 * 3.14159265358979323846 * 220.0 * static_cast<double>(from + i) / kRate;
        re += a[0][from + i] * std::cos(w), im -= a[0][from + i] * std::sin(w);
      }
      return std::atan2(im, re);
    };
    const size_t last = a[0].size() - kWindow;
    double turn = phase(last) - phase(last - kWindow);
    turn -= 2.0 * 3.14159265358979323846 * std::round(turn / (2.0 * 3.14159265358979323846));
    return 220.0 + turn / (2.0 * 3.14159265358979323846) * kRate / static_cast<double>(kWindow);
  };
  auto cents = [](double f) { return 1200.0 * std::log2(f / 220.0); };
  std::map<std::string, double> op{{"Operator.0/Volume", 1.0}, {"Operator.0/Envelope/SustainLevel", 1.0}, {"Globals/Volume", 0.5},
                                   {"Globals/SpreadAmount", 100.0}};
  const golden::Channels spread = play({device("Operator", op)}, false);
  CHECK(cents(hz(side(spread, 0))) == doctest::Approx(-10.0).epsilon(0.05));
  CHECK(cents(hz(side(spread, 1))) == doctest::Approx(10.0).epsilon(0.05));

  std::map<std::string, double> wt{{"Voice_Modulators_AmpEnvelope_Sustain", 1.0}, {"Voice_Modulators_AmpEnvelope_Times_Attack", 0.001},
                                   {"Volume", 0.5}, {"Voice_Unison_Mode", 1.0}, {"Voice_Unison_VoiceCount", 2.0}, {"Voice_Unison_Amount", 0.4}};
  const golden::Channels unison = play({device("InstrumentVector", wt)}, false);
  CHECK(cents(hz(side(unison, 0))) == doctest::Approx(-20.0).epsilon(0.05));
  CHECK(cents(hz(side(unison, 1))) == doctest::Approx(20.0).epsilon(0.05));
  // Three voices end the note as one does (the envelope is the last block): there is sound, and in both ears.
  wt["Voice_Unison_VoiceCount"] = 3.0;
  const golden::Channels three = play({device("InstrumentVector", wt)}, false);
  CHECK(level(side(three, 0)) > -30.0);
  CHECK(level(side(three, 1)) > -30.0);
}

TEST_CASE("als playback: a Wavetable's Basic Shapes — a sine, a triangle, a saw and a square along its position") {
  constexpr size_t kPeriods = 2400;  // 11 periods of 220 Hz
  auto harmonic = [&](double position, int h) {
    const golden::Channels a = play({device("InstrumentVector", {{"Voice_Modulators_AmpEnvelope_Sustain", 1.0},
                                                                 {"Voice_Modulators_AmpEnvelope_Times_Attack", 0.001},
                                                                 {"Volume", 0.5},
                                                                 {"Voice_Oscillator1_Wavetables_WavePosition", position}})}, false);
    return toneAt(a, 220.0 * h, kPeriods) / toneAt(a, 220.0, kPeriods);
  };
  CHECK(harmonic(0.0, 3) < 1e-3);
  CHECK(harmonic(1.0 / 3.0, 3) == doctest::Approx(1.0 / 9.0).epsilon(0.05));
  CHECK(harmonic(2.0 / 3.0, 2) == doctest::Approx(1.0 / 2.0).epsilon(0.05));
  CHECK(harmonic(1.0, 3) == doctest::Approx(1.0 / 3.0).epsilon(0.05));
  CHECK(harmonic(1.0, 2) < 1e-2);
}

TEST_CASE("als playback: a set in 15 equal steps — a plug-in off the tuning gets Live's key numbers and no pitch, one on it the "
          "tuned pitches") {
  using pq::plugins::PluginFormat;
  const std::string path = pqt::synthPath(PluginFormat::Vst3);
  const pq::plugins::PluginDescriptor desc = pqt::describeOne(path);
  REQUIRE_FALSE(desc.uid.empty());
  // The plug-in's binary stays loaded: its log lives in it.
  struct Loaded {
    HMODULE m;
    ~Loaded() { FreeLibrary(m); }
  } keep{LoadLibraryW(pqt::binaryPath(path).wstring().c_str())};
  REQUIRE(keep.m != nullptr);
  const std::vector<int32_t> keys{67, 70, 77, 14};
  for (const bool onTuning : {false, true}) {
    CAPTURE(onTuning);
    AlsSet set;
    AlsTuning fifteen;
    for (int i = 0; i < 15; ++i) fifteen.cents.push_back(80.0 * i);
    fifteen.ratios.resize(15);
    fifteen.octaveRatio = tuning::Rational{2};
    fifteen.referenceHz = 698.2205810546875;
    fifteen.firstKey = 64;
    set.tuning = fifteen;
    AlsTrack t;
    t.kind = AlsTrack::Kind::Midi;
    t.id = 1;
    t.name = "T";
    AlsClip c;
    for (size_t i = 0; i < keys.size(); ++i) {
      AlsNote n;
      n.key = keys[i];
      n.time = 0.25 * static_cast<double>(i);
      n.duration = 0.25;
      c.notes.push_back(n);
    }
    t.clips.push_back(std::move(c));
    AlsDevice d = device("PluginDevice");
    d.pluginFormat = "vst3";
    d.pluginUid = desc.uid;
    d.pluginInstrument = true;
    d.pluginUsesTuning = onTuning;
    t.devices.push_back(std::move(d));
    set.tracks.push_back(std::move(t));
    DocumentStore store;
    store.setDeviceLibrary(&library());
    ops::AlsImportOptions opt;
    opt.replaceProject = true;
    opt.findPlugin = [&](std::string_view, std::string_view) { return std::optional<PluginRef>(app::pluginRefOf(desc)); };
    test_blocks::dispatchEdit(store, ops::importAls(*store.current(), store.ids(), set, opt));

    (void)pqt::drainLog(path);
    auto link = app::makeOfflineLink(store.current(), kRate, "", 0, false);
    REQUIRE_MESSAGE(link.ok(), (link.ok() ? std::string() : link.error().message));
    REQUIRE((*link)->settleOffline(0, app::kSettleMinSeconds, app::kSettleMaxSeconds).ok());
    engine::BufferSink sink;
    REQUIRE((*link)->renderOffline(0, 48000, sink).ok());
    link->reset();
    const std::vector<PqTestLogEntry> log = pqt::drainLog(path);
    std::vector<PqTestLogEntry> ons;
    std::vector<double> pitch;  // what each note-on plays, as a fractional key: its key + its tuning expression
    size_t moved = 0;
    for (size_t i = 0; i < log.size(); ++i) {
      if (log[i].kind == kPqLogBend || log[i].kind == kPqLogExpression) ++moved;
      if (log[i].kind != kPqLogNoteOn) continue;
      ons.push_back(log[i]);
      pitch.push_back(log[i].key);
      for (size_t j = i + 1; j < log.size() && log[j].block == log[i].block && log[j].offset == log[i].offset; ++j)
        if (log[j].kind == kPqLogExpression && log[j].expr == 2 && log[j].noteId == log[i].noteId) pitch.back() = log[i].key + log[j].value;
    }
    REQUIRE(ons.size() == keys.size());
    for (size_t i = 0; i < keys.size(); ++i) {
      CAPTURE(keys[i]);
      if (onTuning) CHECK(pitch[i] == doctest::Approx(69.0 + 12.0 * std::log2(fifteen.keyHz(keys[i]) / 440.0)).epsilon(1e-5));
      else CHECK(ons[i].key == keys[i]);
    }
    if (onTuning) CHECK(ons[0].key != keys[0]);
    else CHECK(moved == 0);
  }
}

TEST_CASE("als playback: the state blob of an imported VST3 is one its loader takes") {
  using pq::plugins::PluginDescriptor, pq::plugins::PluginFormat, pq::plugins::PluginInstance;
  const PluginDescriptor desc = pqt::describeOne(pqt::synthPath(PluginFormat::Vst3));
  REQUIRE_FALSE(desc.uid.empty());
  auto made = PluginInstance::create(desc);
  REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
  PluginInstance& p = **made;
  REQUIRE(p.activate(kRate, kBlock).ok());
  std::vector<float> l(kBlock), r(kBlock);
  float* out[2] = {l.data(), r.data()};
  pq::plugins::ProcessBlock b;
  b.frames = kBlock;
  b.out = out;
  b.outChannels = 2;
  p.setParam(1, 0.8);
  p.process(b);
  const auto saved = p.saveState();
  REQUIRE(saved.ok());
  // The two states inside it, as a Live Set stores them.
  size_t at = 0;
  auto u32 = [&] {
    REQUIRE(at + 4 <= saved->size());
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= static_cast<uint32_t>((*saved)[at + static_cast<size_t>(i)]) << (8 * i);
    at += 4;
    return v;
  };
  auto bytes = [&](uint32_t n) {
    REQUIRE(at + n <= saved->size());
    std::vector<uint8_t> v(saved->begin() + static_cast<std::ptrdiff_t>(at), saved->begin() + static_cast<std::ptrdiff_t>(at + n));
    at += n;
    return v;
  };
  (void)u32();  // "PQPS"
  (void)bytes(u32());
  (void)u32();  // "PQV3"
  const std::vector<uint8_t> processor = bytes(u32()), controller = bytes(u32());
  CHECK_FALSE(processor.empty());

  const std::vector<uint8_t> blob = ops::vst3StateBlob(desc.uid, processor, controller);
  CHECK(blob == *saved);
  auto fresh = PluginInstance::create(desc);
  REQUIRE(fresh.ok());
  REQUIRE((*fresh)->getParam(1) == doctest::Approx(0.5));  // its default
  const Status loaded = (*fresh)->loadState(blob);
  REQUIRE_MESSAGE(loaded.ok(), (loaded.ok() ? std::string() : loaded.error().message));
  CHECK((*fresh)->getParam(1) == doctest::Approx(0.8));
}
