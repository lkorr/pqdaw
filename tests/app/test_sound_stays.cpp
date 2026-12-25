// BR25.E (edit_devices.h "Sound stays"): what is added to a track that plays never silences it nor puts a constant on the master. Every
// stock effect module, in every way the document has of adding one to a signal path, heard; and what must go on as it was: synths built
// from single modules where the notes arrive, an Envelope in a rack chain's voices, what is wired by hand.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "dynamics_fixture.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_panels.h"
#include "pq/document/main_path.h"
#include "pq/document/meta.h"
#include "pq/document/modules.h"
#include "pq/document/modules_imager.h"
#include "pq/document/racks.h"
#include "pq/document/wire_depth.h"

using namespace pq;
using namespace pq::doc;
namespace dyn = dynamics_fixture;

namespace {

constexpr double kTone = 0.25;  // the peak of the 1 kHz tone the audio track plays

struct Song {
  DocumentStore store;
  TrackId track;
  DeviceId source;  // Audio: the block that plays the tone; Midi: the synth
  std::vector<DeviceId> beside;  // what the last edit says it left beside a path
  explicit Song(TrackKind kind, std::string_view synth = {}) {
    store.setDeviceLibrary(&dyn::library());
    track = run(ops::createTrack(doc(), store.ids(), kind)).tracks.at(0);
    if (kind == TrackKind::Audio) {
      IdSource ids;
      source = run(ops::pasteBlocks(doc(), store.ids(), track, dyn::sourceBlocks(ids, kTone, {}, true))).devices.at(0);
      run(ops::insertOnPath(doc(), store.ids(), source, 0));
      return;
    }
    // (a new MIDI track brings the default synth: gone, or `synth` in its place)
    const std::vector<DeviceId> brought = path();
    run(ops::dissolveDevices(doc(), store.ids(), &dyn::library(), brought));
    REQUIRE(path().empty());
    REQUIRE(store.dispatch(AddClip{track, playback_fixture::clip(store.ids(), 0, 17 * kPpq, {playback_fixture::note(store.ids(), 0, 16 * kPpq, 0)}, "Notes")}).ok());
    if (!synth.empty()) source = add("module:" + std::string(synth), DeviceKind::Instrument);
  }
  const Project& doc() const { return *store.current(); }
  ops::Edit run(const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
    beside = e->beside;
    return *e;
  }
  DeviceId add(const std::string& patch, DeviceKind kind = DeviceKind::AudioEffect, uint32_t slot = kAppend) {
    return patch.starts_with(kMetaDevicePrefix) ? run(ops::addMetaDevice(doc(), store.ids(), track, patch.substr(kMetaDevicePrefix.size()), slot)).devices.at(0)
                                                : run(ops::addDevice(doc(), store.ids(), track, patch, kind, slot)).devices.at(0);
  }
  std::vector<DeviceId> path() const {
    std::vector<DeviceId> out;
    for (const Device* d : mainPath(doc(), *findTrackPtr(doc(), track)).blocks) out.push_back(d->id);
    return out;
  }
  // A rack at the end of the path: its one chain.
  DeviceId rack(std::string_view kind) {
    (void)add(std::string(kind), kind == kInstrumentRack ? DeviceKind::Instrument : DeviceKind::AudioEffect);
    return findRacks(doc(), *findTrackPtr(doc(), track)).at(0).chains.at(0).id;
  }
  std::vector<DeviceId> inChain(DeviceId chain) const {
    std::vector<DeviceId> out;
    const std::vector<RackInfo> racks = findRacks(doc(), *findTrackPtr(doc(), track));
    for (const Device* d : racks.at(0).findChain(chain)->devices) out.push_back(d->id);
    return out;
  }
  // The source of the one cable into `d`'s main input (invalid: none).
  std::vector<DeviceId> feeds(DeviceId d) const {
    std::vector<DeviceId> out;
    for (const Wire& w : wiresOf(doc()))
      if (!w.toMixer() && w.to == d && w.param.empty()) out.push_back(w.from);
    return out;
  }
};

struct Heard {
  double tone = 0.0, dc = 0.0, rms = 0.0;
};
Heard hear(const Snapshot& s, double hz = 1000.0) {
  const uint32_t frames = 48000, from = 36000;  // (a whole number of the tone's periods is measured, after a Delay Tap's half second)
  const golden::Channels o = dyn::render(s, frames + dyn::kBlock);
  Heard h;
  double a = 0.0, b = 0.0;
  for (uint32_t i = from; i < frames; ++i) {
    const double x = o[0][i], w = 2.0 * 3.14159265358979323846 * hz * i / dyn::kRate;
    a += x * std::sin(w), b += x * std::cos(w), h.dc += x, h.rms += x * x;
  }
  const double n = frames - from;
  h.tone = 2.0 * std::sqrt(a * a + b * b) / n, h.dc = std::fabs(h.dc) / n, h.rms = std::sqrt(h.rms / n);
  return h;
}

// What stands beside the path of a track that plays, by the rule: it reads no sound, or gives none.
bool standsAside(std::string_view key) {
  for (const std::string_view k : {"lfo", "spread", "unpack", "lane_pack", "noise", "phase_acc", "envelope", "envelope_follower", "transient_detector"})
    if (k == key) return true;
  return false;
}
// Of these the ones that take the sound to measure or shape it: they get a cable from it.
bool listens(std::string_view key) { return key == "envelope" || key == "envelope_follower" || key == "transient_detector"; }

std::vector<std::string> effectModules() {
  std::vector<std::string> out;
  for (const ModuleInfo& m : moduleInfos())
    if (!m.instrument) out.emplace_back(m.key);
  return out;
}

}  // namespace

// Every way of adding one to a path that plays: the path is what it was, or has the module at its place; what does not go in stands at the
// track's top level, unwired or with one cable from what arrives there.
TEST_CASE("sound stays: every stock module goes into a path that plays only if the sound comes out of it, however it is added") {
  using Way = std::function<DeviceId(Song&, const std::string&)>;
  const auto off = [](Song& s, const std::string& patch) { return s.add(patch, DeviceKind::AudioEffect, ops::kOffPath); };
  const std::pair<const char*, Way> ways[] = {
      {"added (the Device view, the browser)", [](Song& s, const std::string& patch) { return s.add(patch); }},
      {"a preset, a paste", [](Song& s, const std::string& patch) {
         return s.run(ops::pasteDevices(s.doc(), s.store.ids(), s.track, ops::deviceSetOf(moduleBlocks(findModule(patch.substr(7))->kind)))).devices.at(0);
       }},
      {"from the free rack", [&](Song& s, const std::string& patch) {
         const DeviceId d = off(s, patch);
         (void)s.run(ops::dropOnPath(s.doc(), s.store.ids(), &dyn::library(), d, 1));
         return d;
       }},
      {"Tab on the cable", [&](Song& s, const std::string& patch) {
         const DeviceId d = off(s, patch);
         (void)s.run(ops::spliceIntoWire(s.doc(), s.store.ids(), &dyn::library(), d, mainPath(s.doc(), *findTrackPtr(s.doc(), s.track)).links.at(1)));
         return d;
       }},
      {"dropped on the cable", [&](Song& s, const std::string& patch) {
         const DeviceId d = off(s, patch);
         ops::SeriesPlace at;
         at.wire = mainPath(s.doc(), *findTrackPtr(s.doc(), s.track)).links.at(1);
         const DeviceId one[1] = {d};
         // (Refused where nothing would come of it: it stays where it was put down.)
         const ops::EditResult e = ops::placeInSeries(s.doc(), s.store.ids(), &dyn::library(), one, at);
         if (e.ok()) (void)s.run(e);
         else s.beside = {d};
         return d;
       }},
  };
  for (const std::string& key : effectModules())
    for (const auto& [name, way] : ways) {
      CAPTURE(key);
      INFO("way: " << std::string(name));
      Song s(TrackKind::Audio);
      const DeviceId d = way(s, "module:" + key);
      CHECK(s.beside == (standsAside(key) ? std::vector<DeviceId>{d} : std::vector<DeviceId>{}));
      CHECK(ops::outputUnwired(s.doc(), d) == standsAside(key));
      CHECK(s.path() == (standsAside(key) ? std::vector<DeviceId>{s.source} : std::vector<DeviceId>{s.source, d}));
      CHECK(s.feeds(d) == (!standsAside(key) || listens(key) ? std::vector<DeviceId>{s.source} : std::vector<DeviceId>{}));
      CHECK_FALSE(findDevice(s.doc(), d).device->group.valid());
    }
}

TEST_CASE("sound stays: every stock module added to a track that plays: it still sounds, and no constant reaches the master" * doctest::test_suite("slow")) {
  const double alone = hear(Song(TrackKind::Audio).store.current()).tone;
  REQUIRE(alone == doctest::Approx(kTone).epsilon(0.01));
  for (const std::string& key : effectModules()) {
    CAPTURE(key);
    Song s(TrackKind::Audio);
    (void)s.add("module:" + key);
    const Heard h = hear(s.store.current());
    CHECK(dyn::db(h.tone / alone) > -26.0);  // (an effect may turn it down)
    CHECK(dyn::db(h.dc) < -60.0);
    // The same behind it in a rack's chain.
    Song r(TrackKind::Audio);
    const DeviceId chain = r.rack(kAudioEffectRack);
    (void)r.run(ops::addToChain(r.doc(), r.store.ids(), chain, "module:" + key, DeviceKind::AudioEffect));
    const Heard c = hear(r.store.current());
    CHECK(dyn::db(c.tone / alone) > -26.0);
    CHECK(dyn::db(c.dc) < -60.0);
  }
}

TEST_CASE("sound stays: a rack chain's series by the same rule; what stands aside does so at the track's top level, fed from outside the chain") {
  for (const std::string& key : effectModules()) {
    CAPTURE(key);
    const std::string patch = "module:" + key;
    Song s(TrackKind::Audio);
    const DeviceId chain = s.rack(kAudioEffectRack);
    const DeviceId util = s.run(ops::addToChain(s.doc(), s.store.ids(), chain, "module:utility", DeviceKind::AudioEffect)).devices.at(0);
    // At the head of the chain (what feeds the rack arrives), behind the Utility, and a free block dragged in.
    const DeviceId head = s.run(ops::addToChain(s.doc(), s.store.ids(), chain, patch, DeviceKind::AudioEffect, 0)).devices.at(0);
    const DeviceId tail = s.run(ops::addToChain(s.doc(), s.store.ids(), chain, patch, DeviceKind::AudioEffect)).devices.at(0);
    const DeviceId moved = s.add(patch, DeviceKind::AudioEffect, ops::kOffPath);
    (void)s.run(ops::moveIntoChain(s.doc(), s.store.ids(), moved, kAppend, chain));
    CHECK(s.inChain(chain) == (standsAside(key) ? std::vector<DeviceId>{util} : std::vector<DeviceId>{head, util, tail, moved}));
    if (!standsAside(key)) continue;
    CHECK(s.beside == std::vector<DeviceId>{moved});
    for (const DeviceId d : {head, tail, moved}) CHECK_FALSE(findDevice(s.doc(), d).device->group.valid());
    CHECK(s.feeds(head) == (listens(key) ? std::vector<DeviceId>{s.source} : std::vector<DeviceId>{}));
    CHECK(s.feeds(tail) == (listens(key) ? std::vector<DeviceId>{util} : std::vector<DeviceId>{}));
    CHECK(s.feeds(moved) == s.feeds(tail));
    // Another block put into the chain afterwards leaves the cables beside it alone.
    (void)s.run(ops::addToChain(s.doc(), s.store.ids(), chain, "module:saturator", DeviceKind::AudioEffect));
    CHECK(s.feeds(tail) == s.feeds(moved));
    CHECK(s.inChain(chain).size() == 2);
    // A chain of its own: none is made for it.
    const size_t chains = findRacks(s.doc(), *findTrackPtr(s.doc(), s.track)).at(0).chains.size();
    const DeviceId own = s.run(ops::addChainWithDevice(s.doc(), s.store.ids(), chain, patch, DeviceKind::AudioEffect)).devices.at(0);
    (void)s.run(ops::moveDeviceToNewChain(s.doc(), s.store.ids(), s.add(patch, DeviceKind::AudioEffect, ops::kOffPath), chain));
    CHECK(findRacks(s.doc(), *findTrackPtr(s.doc(), s.track)).at(0).chains.size() == chains);
    CHECK(s.feeds(own) == s.feeds(head));
  }
}

// Where notes arrive nothing is asked: a synth is built from single modules by adding them.
TEST_CASE("sound stays: on a MIDI track without an instrument modules go where they are put, as they did") {
  const std::vector<std::vector<const char*>> builds = {
      {"phase_acc"}, {"phase_acc", "wavetable"}, {"utility", "phase_acc", "wavetable"}, {"eq", "phase_acc", "wavetable"},
      {"stereo_imager", "phase_acc", "wavetable"}, {"convolution", "noise"}, {"lfo"}, {"spread"}, {"noise"}, {"envelope"},
      {"phase_acc", "saturator", "wavetable", "saturator"}};
  for (const std::vector<const char*>& b : builds) {
    std::string name;
    Song s(TrackKind::Midi);
    std::vector<DeviceId> want;
    for (const char* key : b) {
      name += std::string(name.empty() ? "" : " > ") + key;
      want.push_back(s.add("module:" + std::string(key)));
    }
    CAPTURE(name);
    CHECK(s.path() == want);
  }
  // The note's Hz as it comes, then through the oscillator: both play.
  Song s(TrackKind::Midi);
  const double hz = 440.0 * std::exp2(-9.0 / 12.0);
  CHECK(hear(s.store.current(), hz).rms < 1e-6);
  (void)s.add("module:utility");
  (void)s.add("module:phase_acc");
  (void)s.add("module:wavetable");
  const double plays = hear(s.store.current(), hz).tone;
  CHECK(dyn::db(plays) > -6.0);
  // From there on it is a track that plays: an Envelope would be silent on its path (no voice opens its gate there).
  const std::vector<DeviceId> synth = s.path();
  const DeviceId env = s.add("module:envelope");
  CHECK(s.path() == synth);
  CHECK(s.feeds(env) == std::vector<DeviceId>{synth.back()});
  CHECK(hear(s.store.current(), hz).tone == doctest::Approx(plays));
}

TEST_CASE("sound stays: behind a synth sound arrives; in front of it, and in its voices, the notes do") {
  for (const std::string& key : effectModules()) {
    CAPTURE(key);
    Song s(TrackKind::Midi, "wavetable_synth");
    const DeviceId d = s.add("module:" + key);
    CHECK(s.path() == (standsAside(key) ? std::vector<DeviceId>{s.source} : std::vector<DeviceId>{s.source, d}));
    CHECK(s.feeds(d) == (!standsAside(key) || listens(key) ? std::vector<DeviceId>{s.source} : std::vector<DeviceId>{}));
  }
  // An Instrument Rack's chain: an Envelope behind the synth there runs in its voices, and shapes the notes: it stays in the series. The
  // others that give no sound stand beside the rack.
  for (const std::string& key : effectModules()) {
    CAPTURE(key);
    Song s(TrackKind::Midi);
    const DeviceId chain = s.rack(kInstrumentRack);
    // (A chain without its instrument: as it was.)
    if (key == "envelope") {
      Song e(TrackKind::Midi);
      const DeviceId empty = e.rack(kInstrumentRack);
      const DeviceId in = e.run(ops::addToChain(e.doc(), e.store.ids(), empty, "module:lfo", DeviceKind::AudioEffect)).devices.at(0);
      CHECK(findDevice(e.doc(), in).device->group == empty);
    }
    const DeviceId synth = s.run(ops::addToChain(s.doc(), s.store.ids(), chain, "module:wavetable_synth", DeviceKind::Instrument)).devices.at(0);
    const DeviceId d = s.run(ops::addToChain(s.doc(), s.store.ids(), chain, "module:" + key, DeviceKind::AudioEffect)).devices.at(0);
    const bool in = !standsAside(key) || key == "envelope";
    CHECK(s.inChain(chain) == (in ? std::vector<DeviceId>{synth, d} : std::vector<DeviceId>{synth}));
    if (!in) CHECK(s.feeds(d) == (listens(key) ? std::vector<DeviceId>{synth} : std::vector<DeviceId>{}));
    if (key == "envelope" || key == "envelope_follower" || key == "noise") CHECK(dyn::db(hear(s.store.current()).rms) > -40.0);
  }
}

// A native engine alone (the + menu's Modules): into the synth's voices, or beside it.
TEST_CASE("sound stays: a native engine added to a synth goes into its voices only if their sound comes out of it") {
  for (const auto& [type, in] : {std::pair{"envelope", true}, {"oscilloscope", true}, {"noise", false}}) {
    INFO("engine: " << std::string(type));
    Song s(TrackKind::Midi, "wavetable_synth");
    const DeviceId d = s.add("meta:" + std::string(type));
    CHECK((findDevice(s.doc(), d).device->group == s.source) == in);
    CHECK(s.path() == std::vector<DeviceId>{s.source});
    CHECK(dyn::db(hear(s.store.current()).rms) > -40.0);
  }
  for (const auto& [type, in] : {std::pair{"envelope", false}, {"spectrum", true}, {"wavetable", true}, {"noise", false}, {"sampler", false}}) {
    INFO("engine: " << std::string(type));
    Song s(TrackKind::Audio);
    const DeviceId d = s.add("meta:" + std::string(type));
    CHECK(s.path() == (in ? std::vector<DeviceId>{s.source, d} : std::vector<DeviceId>{s.source}));
  }
}

TEST_CASE("sound stays: a device on the path replaced by one the sound does not come out of: the path closes round it") {
  const auto engine = [](std::string_view type) {
    auto d = std::make_shared<Device>(*makeDevice(DeviceId{1}, std::string(kMetaDevicePrefix) + std::string(type), DeviceKind::AudioEffect));
    d->meta = std::make_shared<const MetaMap>(MetaMap{MetaEntry{"", defaultMetaInstance(*meta::findType(type))}});
    return d;
  };
  for (const auto& [type, in, fed] : {std::tuple{"noise", false, false}, {"envelope", false, true}, {"spectrum", true, true}}) {
    INFO("engine: " << std::string(type));
    Song s(TrackKind::Audio);
    const DeviceId d = s.add("meta:oscilloscope"), after = s.add("module:utility");
    (void)s.run(ops::replaceDevice(s.doc(), s.store.ids(), d, *engine(type), {}));
    CHECK(s.beside == (in ? std::vector<DeviceId>{} : std::vector<DeviceId>{d}));
    CHECK(findDevice(s.doc(), d).device->patch == "meta:" + std::string(type));
    CHECK(s.path() == (in ? std::vector<DeviceId>{s.source, d, after} : std::vector<DeviceId>{s.source, after}));
    CHECK(s.feeds(d) == (fed ? std::vector<DeviceId>{s.source} : std::vector<DeviceId>{}));
    CHECK(s.feeds(after) == std::vector<DeviceId>{in ? d : s.source});
    // In a chain.
    Song r(TrackKind::Audio);
    const DeviceId chain = r.rack(kAudioEffectRack);
    const DeviceId x = r.add("meta:oscilloscope", DeviceKind::AudioEffect, ops::kOffPath);
    (void)r.run(ops::moveIntoChain(r.doc(), r.store.ids(), x, 0, chain));
    REQUIRE(r.inChain(chain) == std::vector<DeviceId>{x});
    (void)r.run(ops::replaceDevice(r.doc(), r.store.ids(), x, *engine(type), {}));
    CHECK(r.inChain(chain) == (in ? std::vector<DeviceId>{x} : std::vector<DeviceId>{}));
    CHECK(findDevice(r.doc(), x).device->group.valid() == in);
    if (!in) CHECK(r.feeds(x) == (fed ? std::vector<DeviceId>{r.source} : std::vector<DeviceId>{}));
    CHECK(dyn::db(hear(r.store.current()).tone / kTone) > -1.0);
  }
}

// What the user wires by hand is what they get, and goes on being it.
TEST_CASE("sound stays: a module put on the path by hand stays there, moved along it too; a cable to a knob takes any") {
  Song s(TrackKind::Audio);
  const DeviceId util = s.add("module:utility"), noise = s.add("module:noise");
  REQUIRE(s.path() == std::vector<DeviceId>{s.source, util});
  (void)s.run(ops::insertOnPath(s.doc(), s.store.ids(), noise, 2));
  CHECK(s.path() == std::vector<DeviceId>{s.source, util, noise});
  (void)s.run(ops::moveOnPath(s.doc(), s.store.ids(), &dyn::library(), noise, s.track, 1));
  CHECK(s.path() == std::vector<DeviceId>{s.source, noise, util});
  const DeviceId one[1] = {noise};
  ops::SeriesPlace at;
  at.wire = mainPath(s.doc(), *findTrackPtr(s.doc(), s.track)).links.back();
  (void)s.run(ops::placeInSeries(s.doc(), s.store.ids(), &dyn::library(), one, at));
  CHECK(s.path() == std::vector<DeviceId>{s.source, util, noise});
  // An LFO on the Utility's Gain; a Spread, an Envelope Follower put into that cable: there.
  Song k(TrackKind::Audio);
  const DeviceId u = k.add("module:utility"), mod = k.add("module:lfo");
  Wire w;
  w.from = mod;
  w.port = std::string(kMainPort);
  w.to = test_blocks::member(k.doc(), u, "Gain");
  w.param = std::string(kValueParam);
  const WireId cable = k.run(ops::connect(k.doc(), k.store.ids(), w)).wires.at(0);
  const DeviceId ef = k.add("module:envelope_follower", DeviceKind::AudioEffect, ops::kOffPath);
  (void)k.run(ops::spliceIntoWire(k.doc(), k.store.ids(), &dyn::library(), ef, cable));
  CHECK(k.feeds(ef) == std::vector<DeviceId>{mod});
  CHECK(std::any_of(wiresOf(k.doc()).begin(), wiresOf(k.doc()).end(), [&](const Wire& x) { return x.from == ef && x.to == w.to; }));
}

// Copies: blocks that follow each other go in as one or stand beside as one.
TEST_CASE("sound stays: a pasted run of blocks goes into a path that plays as one, or stands beside it as one with its cables") {
  Song m(TrackKind::Audio);  // (wired there by hand)
  const DeviceId pa = m.add("module:phase_acc", DeviceKind::AudioEffect, ops::kOffPath), wt = m.add("module:wavetable"), sat = m.add("module:saturator");
  (void)m.run(ops::insertOnPath(m.doc(), m.store.ids(), pa, 1));
  REQUIRE(m.path() == std::vector<DeviceId>{m.source, pa, wt, sat});
  const DeviceId three[3] = {pa, wt, sat}, two[2] = {wt, sat};
  Song s(TrackKind::Audio);
  // The phase and what it drives: beside, joined as they were.
  const auto run = ops::copyDevices(m.doc(), three);
  REQUIRE(run.ok());
  const ops::Edit e = s.run(ops::pasteDevices(s.doc(), s.store.ids(), s.track, *run));
  REQUIRE(e.devices.size() == 3);
  CHECK(e.beside == e.devices);
  CHECK(s.path() == std::vector<DeviceId>{s.source});
  CHECK(s.feeds(e.devices[0]).empty());
  CHECK(s.feeds(e.devices[1]) == std::vector<DeviceId>{e.devices[0]});
  CHECK(s.feeds(e.devices[2]) == std::vector<DeviceId>{e.devices[1]});
  // Without the phase they shape what arrives: in.
  const auto pair = ops::copyDevices(m.doc(), two);
  REQUIRE(pair.ok());
  const ops::Edit f = s.run(ops::pasteDevices(s.doc(), s.store.ids(), s.track, *pair));
  CHECK(s.path() == std::vector<DeviceId>{s.source, f.devices.at(0), f.devices.at(1)});
  CHECK(f.beside.empty());
  // On a MIDI track without an instrument the three play the notes.
  Song n(TrackKind::Midi);
  const ops::Edit g = n.run(ops::pasteDevices(n.doc(), n.store.ids(), n.track, *run));
  CHECK(n.path() == g.devices);
  // An Envelope Follower copied with its cable to a knob, then a Saturator on the path: only the latter goes in.
  const DeviceId ef = s.add("module:envelope_follower");
  const DeviceId dup[2] = {f.devices.at(1), ef};
  const std::vector<DeviceId> before = s.path();
  const ops::Edit d = s.run(ops::duplicateDevices(s.doc(), s.store.ids(), dup));
  CHECK(s.path().size() == before.size() + 1);
  CHECK(ops::outputUnwired(s.doc(), d.devices.back()));
}

// The way back to the sound is looked for through every cable: one that leads to a block without sound does not hide the other.
TEST_CASE("sound stays: a path's end fed by a block that plays and by one that measures plays, whichever cable is the older one") {
  for (const bool meterFirst : {true, false}) {
    CAPTURE(meterFirst);
    Song s(TrackKind::Audio);
    const auto off = [&](const char* patch) { return s.add(patch, DeviceKind::AudioEffect, ops::kOffPath); };
    const auto cable = [&](DeviceId from, DeviceId to) {  // (`to` invalid: the mixer)
      Wire w;
      w.from = from;
      w.to = to;
      if (!to.valid()) w.mixer = s.track;
      (void)s.run(ops::connect(s.doc(), s.store.ids(), w));
    };
    const DeviceId util = s.add("module:utility"), meter = off("module:envelope_follower"), sat = off("module:saturator"), sum = off("module:utility");
    const WireId last[1] = {mainPath(s.doc(), *findTrackPtr(s.doc(), s.track)).links.back()};
    (void)s.run(ops::deleteWires(s.doc(), last));
    const std::vector<DeviceId> both = meterFirst ? std::vector<DeviceId>{meter, sat} : std::vector<DeviceId>{sat, meter};
    for (const DeviceId d : both) cable(util, d);
    for (const DeviceId d : both) cable(d, sum);
    cable(sum, {});
    const std::vector<DeviceId> path = s.path();
    REQUIRE(path.back() == sum);
    const DeviceId lfo = s.add("module:lfo");
    CHECK(s.path() == path);
    CHECK(s.beside == std::vector<DeviceId>{lfo});
    CHECK(s.feeds(lfo).empty());
    CHECK(dyn::db(hear(s.store.current()).tone / kTone) > -26.0);
    const DeviceId util2 = s.add("module:utility");
    CHECK(s.path().back() == util2);
    CHECK(s.beside.empty());
  }
}

// So is a cable from a block's second output: the Sampler engine's gate, next to its sound.
TEST_CASE("sound stays: a block whose gate and whose sound feed the path's end plays, whichever cable is the older one") {
  for (const bool gateFirst : {true, false}) {
    CAPTURE(gateFirst);
    Song s(TrackKind::Midi);
    const DeviceId sampler = s.add("meta:sampler"), util = s.add("module:utility");
    const std::vector<DeviceId> path{sampler, util};
    REQUIRE(s.path() == path);
    const WireId sound[1] = {mainPath(s.doc(), *findTrackPtr(s.doc(), s.track)).links.at(1)};
    if (gateFirst) (void)s.run(ops::deleteWires(s.doc(), sound));
    Wire w;
    w.from = sampler;
    w.to = util;
    w.port = "gateOut";
    const WireId gate = s.run(ops::connect(s.doc(), s.store.ids(), w)).wires.at(0);
    REQUIRE(declaredRange(s.doc(), *findWire(s.doc(), gate)).lo >= 0.0);
    w.port.clear();
    if (gateFirst) (void)s.run(ops::connect(s.doc(), s.store.ids(), w));
    REQUIRE(s.feeds(util) == std::vector<DeviceId>{sampler, sampler});
    REQUIRE(s.path() == path);
    const DeviceId lfo = s.add("module:lfo");
    CHECK(s.path() == path);
    CHECK(s.beside == std::vector<DeviceId>{lfo});
  }
}

// Beside is what the rule left out, not what has no cable out of it: at the end of a path another block's cable has taken the mixer from.
TEST_CASE("sound stays: an effect added to the end of a broken path is on it, though nothing takes its output yet") {
  Song s(TrackKind::Audio);
  const DeviceId util = s.add("module:utility"), other = s.add("module:saturator", DeviceKind::AudioEffect, ops::kOffPath);
  const WireId last[1] = {mainPath(s.doc(), *findTrackPtr(s.doc(), s.track)).links.back()};
  (void)s.run(ops::deleteWires(s.doc(), last));
  Wire w;
  w.from = other;
  w.mixer = s.track;
  (void)s.run(ops::connect(s.doc(), s.store.ids(), w));
  const DeviceId added = s.add("module:utility");
  CHECK(s.feeds(added) == std::vector<DeviceId>{util});
  CHECK(ops::outputUnwired(s.doc(), added));
  CHECK(s.beside.empty());
}

// Several blocks go as one when there is a way through them. Each is asked once, however many ways there are (here half a million).
TEST_CASE("sound stays: many blocks cabled to each other, dropped on a cable of the path, go in or stand beside at once") {
  constexpr size_t kBlocks = 21;
  for (const bool last : {false, true}) {  // the block no sound comes out of: where they all end, or one in the middle to go round
    CAPTURE(last);
    Song s(TrackKind::Audio);
    const DeviceId util = s.add("module:utility");
    std::vector<DeviceId> blocks;
    for (size_t i = 0; i < kBlocks; ++i)
      blocks.push_back(s.add(i == (last ? kBlocks - 1 : kBlocks / 2) ? "module:envelope_follower" : "module:utility", DeviceKind::AudioEffect, ops::kOffPath));
    for (size_t i = 0; i < kBlocks; ++i)
      for (size_t k = i + 1; k < kBlocks; ++k) {
        Wire w;
        w.from = blocks[i];
        w.to = blocks[k];
        (void)s.run(ops::connect(s.doc(), s.store.ids(), w));
      }
    REQUIRE(s.path() == std::vector<DeviceId>{s.source, util});
    ops::SeriesPlace at;
    at.wire = mainPath(s.doc(), *findTrackPtr(s.doc(), s.track)).links.back();
    (void)s.run(ops::placeInSeries(s.doc(), s.store.ids(), &dyn::library(), blocks, at));
    CHECK(s.feeds(blocks.front()) == std::vector<DeviceId>{util});
    if (last) {
      CHECK(s.path() == std::vector<DeviceId>{s.source, util});
      CHECK(s.beside == blocks);
    } else {
      CHECK(s.path().back() == blocks.back());
      CHECK(s.beside.empty());
    }
  }
}
