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
  CHECK(db(peak(play({device("Operator")}, false))) < -100.0);
  CHECK(db(peak(play({device("Operator"), device("StereoGain"), cut('A', 0.0)}, false))) < -100.0);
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
