// An instrument that is switched off or gone takes its notes with it (instrument_groups.h "BEHIND A SWITCHED-OFF
// INSTRUMENT"): an effect behind it hears silence, never the note's frequency as audio (110 Hz a constant of +41 dB), and
// another instrument there plays the notes. Through the whole link as the app runs it (dynamics_fixture.h render: every
// block under RtScope; the voice taps and trace taps of the panels in the graph), a held note at the start of the song.
//   every module   the synth switched off, taken away, inside a switched-off group, two of them in a row: what is behind
//                  gives what it gives on a track where nothing plays (a module that makes a sound of its own makes that)
//   racks          the same in an Instrument Rack's chain, behind a rack switched off chain by chain, and a chain without an
//                  instrument
//   notes          go on to an instrument behind (alone the same render), and into an EQ on a track without an instrument
//   edits          deleted with and without its cables, undone, redone
//   playback       off and on again while a note is held, drawn and live: no voice stays, the step no louder than the note itself,
//                  the next note as if nothing had been
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "dynamics_fixture.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/instrument_groups.h"
#include "pq/document/main_path.h"
#include "pq/document/modules.h"
#include "pq/document/store.h"

using namespace pq;
using namespace pq::doc;
using namespace dynamics_fixture;

namespace {

constexpr uint32_t kFrames = 9600;     // 200 ms of the held note
constexpr double kSilent = -100.0;     // dBFS

ops::Edit run(DocumentStore& s, const ops::EditResult& e) {
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  const Status st = s.dispatch(e->command);
  REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
  return *e;
}
double peak(const golden::Channels& a) { return std::max(peakOf(a[0], 0, a[0].size()), peakOf(a[1], 0, a[1].size())); }
double maxDiff(const golden::Channels& a, const golden::Channels& b) {
  double d = 0.0;
  for (size_t c = 0; c < a.size(); ++c)
    for (size_t i = 0; i < std::min(a[c].size(), b[c].size()); ++i)
      d = std::max(d, std::fabs(static_cast<double>(a[c][i]) - b[c][i]));
  return d;
}

// A MIDI track with its default instrument and one held note (A2, 110 Hz).
struct Song {
  DocumentStore store;
  TrackId track;
  explicit Song(TrackKind kind = TrackKind::Midi) {
    store.setDeviceLibrary(&library());
    track = run(store, ops::createTrack(doc(), store.ids(), kind, {}, "T")).tracks.at(0);
    if (kind == TrackKind::Midi)
      REQUIRE(store.dispatch(AddClip{track, playback_fixture::clip(store.ids(), 0, 8 * kPpq,
                                                                   {playback_fixture::note(store.ids(), 0, 8 * kPpq, 0)}, "Held")}).ok());
  }
  const Project& doc() const { return *store.current(); }
  const Track& at() const { return *findTrackPtr(doc(), track); }
  DeviceId head() const { return mainPath(doc(), at()).blocks.at(0)->id; }
  DeviceId add(std::string_view key, uint32_t slot = kAppend) { return test_blocks::addModule(store, track, key, slot); }
  void active(std::vector<DeviceId> d, bool on) { run(store, ops::setDevicesActive(doc(), d, on)); }
  void remove(DeviceId d) { run(store, ops::dissolveDevices(doc(), store.ids(), &library(), std::vector<DeviceId>{d})); }
  golden::Channels play(uint32_t frames = kFrames, bool jit = false) { return render(store.current(), frames, jit); }
  // A module wired onto the path at `slot`: a second instrument, or what would stand beside the path if it were added (edit_devices.h).
  DeviceId second(std::string_view key, uint32_t slot) {
    const DeviceId d = add(key, ops::kOffPath);
    run(store, ops::insertOnPath(doc(), store.ids(), d, slot));
    return d;
  }
  void wire(DeviceId from, std::string_view port, DeviceId to, std::string_view param) {
    Wire w;
    w.id = store.ids().wire();
    w.from = from;
    w.port = std::string(port);
    w.to = to;
    w.param = std::string(param);
    REQUIRE(store.dispatch(AddWire{w}).ok());
  }
  // A group of the user's own round the track's instrument: In → it → Out, on the path in its place.
  DeviceId wrapped() {
    const DeviceId synth = head(), g = store.ids().device();
    REQUIRE(store.dispatch(AddDevice{track, makeGroup(g), kAppend}).ok());
    run(store, ops::insertOnPath(doc(), store.ids(), g, 1));
    run(store, ops::takeOffPath(doc(), store.ids(), &library(), std::vector<DeviceId>{synth}));
    REQUIRE(store.dispatch(SetDeviceGroup{synth, g}).ok());
    wire(g, kGroupInPort, synth, "");
    wire(synth, "", g, kGroupOutPort);
    if (!wiresInto(g)) source(g);
    return g;
  }
  bool wiresInto(DeviceId d) const {
    return std::any_of(wiresOf(doc()).begin(), wiresOf(doc()).end(), [&](const Wire& w) { return w.to == d && w.param.empty(); });
  }
  void source(DeviceId to) {
    Wire w;
    w.id = store.ids().wire();
    w.noteSource = track;
    w.to = to;
    REQUIRE(store.dispatch(AddWire{w}).ok());
  }
  // An Instrument Rack in the synth's place: a chain with an Operator, `chains` of them.
  std::vector<DeviceId> rack(size_t chains) {
    remove(head());
    std::vector<DeviceId> c{run(store, ops::addRack(doc(), store.ids(), track, true, 0)).devices.at(0)};
    while (c.size() < chains) c.push_back(run(store, ops::addChain(doc(), store.ids(), c[0])).devices.at(0));
    return c;
  }
  DeviceId inChain(DeviceId chain, std::string_view key, DeviceKind kind = DeviceKind::AudioEffect) {
    return run(store, ops::addToChain(doc(), store.ids(), chain, std::string(kModuleItemPrefix) + std::string(key), kind)).devices.at(0);
  }
  // Module `key` behind the track's instrument, which is `how`; whether there is anything behind it (an instrument module takes
  // its place instead).
  bool behind(std::string_view how, const ModuleInfo& m) {
    if (how == "gone" || how == "moved") {  // (the block is there first: the instrument is what goes)
      if (m.instrument) return false;
      const DeviceId synth = head();
      second(m.key, kAppend);
      if (how == "gone") remove(synth);
      else {
        const TrackId other = run(store, ops::createTrack(doc(), store.ids(), TrackKind::Midi, {}, "U")).tracks.at(0);
        run(store, ops::moveDevicesToTrack(doc(), store.ids(), &library(), std::vector<DeviceId>{synth}, other));
      }
      return true;
    }
    if (how == "chain" || how == "rack off" || how == "empty rack off") {  // in an Instrument Rack's chain; behind the rack
      const std::vector<DeviceId> c = rack(how == "chain" ? 1 : 2);
      std::vector<DeviceId> off = c;
      if (how != "empty rack off")
        for (const DeviceId x : c) {
          const DeviceId op = inChain(x, "operator", DeviceKind::Instrument);
          if (how == "chain") off = {op};
        }
      if (m.instrument) return false;
      if (how == "chain") inChain(c[0], m.key);
      else second(m.key, kAppend);
      active(off, false);
      return true;
    }
    std::vector<DeviceId> off{how == "group off" ? wrapped() : head()};
    if (how == "two off") off.push_back(second("operator", 1));
    active(off, false);
    second(m.key, static_cast<uint32_t>(off.size()));
    return true;
  }
};
// What every module gives behind an instrument that is `how`, against the module on a track where nothing plays: silence where
// it is silent there, at most full scale where it makes a sound of its own.
// `few`: the modules that pass the note's Hz on or whose panels read it, a control of its own and two instruments, not all.
void behind(std::string_view how, bool jit, bool few) {
  constexpr std::string_view kFew[] = {"eq", "eq_band", "multiband_split", "math", "utility", "lanes", "merge", "lfo", "wavetable_synth", "operator"};
  std::string loud, own, plays;
  size_t silent = 0;
  for (const ModuleInfo& m : moduleInfos()) {
    const std::string key(m.key);
    if (few && std::find(std::begin(kFew), std::end(kFew), m.key) == std::end(kFew)) continue;
    CAPTURE(key);
    CAPTURE(std::string(how));
    Song s, alone(TrackKind::Audio);
    if (!s.behind(how, m)) continue;
    const double got = db(peak(s.play(kFrames, jit)));
    if (m.instrument) {
      plays += key + " " + std::to_string(static_cast<int>(std::lround(got))) + ", ";
      continue;
    }
    alone.second(key, kAppend);
    const double ref = db(peak(alone.play(kFrames, jit)));
    if (ref > kSilent) own += key + " " + std::to_string(static_cast<int>(std::lround(got))) + ", ";
    else ++silent;
    if (got > (ref > kSilent ? std::max(ref, 0.0) + 0.1 : kSilent))
      loud += "\n    " + key + ": " + std::to_string(got) + " dB, where nothing plays " + std::to_string(ref) + " dB";
  }
  MESSAGE("instrument " << std::string(how) << std::string(jit ? " (JIT)" : "") << ": " << silent
                        << " modules silent; with a sound of their own: " << own << "instruments: " << plays);
  CHECK_MESSAGE(loud.empty(), loud);
}

}  // namespace

constexpr const char* kStates[] = {"off", "gone", "moved", "group off", "two off", "chain", "rack off", "empty rack off"};

TEST_CASE("instrument off: what stands behind it is silent, or as loud as where nothing plays: switched off, deleted, moved, in a group or "
          "a rack that is off, in a chain, two of them") {
  for (const char* how : kStates) behind(how, false, true);
}
TEST_CASE("instrument off: the same for every stock module, interpreted" * doctest::test_suite("slow")) {
  for (const char* how : kStates) behind(how, false, false);
}
TEST_CASE("instrument off: the same for every stock module, compiled" * doctest::test_suite("slow")) {
  for (const char* how : {"off", "gone", "chain", "rack off"}) behind(how, true, false);
}

// ---- the notes ----------------------------------------------------------------------------------------------------------

namespace {
// A group of the user's own on the path at `slot`: In → `through` → Out, an Envelope on the knob `knob` of it.
DeviceId ownGroup(Song& s, std::string_view through, std::string_view knob, uint32_t slot) {
  const DeviceId g = s.store.ids().device();
  REQUIRE(s.store.dispatch(AddDevice{s.track, makeGroup(g), kAppend}).ok());
  const DeviceId x = s.add(through, ops::kOffPath), env = s.add("envelope", ops::kOffPath);
  for (const DeviceId d : {x, env}) REQUIRE(s.store.dispatch(SetDeviceGroup{d, g}).ok());
  s.wire(g, kGroupInPort, x, "");
  s.wire(x, "", g, kGroupOutPort);
  s.wire(env, "", test_blocks::member(s.doc(), x, knob), kValueParam);
  run(s.store, ops::insertOnPath(s.doc(), s.store.ids(), g, slot));
  return g;
}
}  // namespace

TEST_CASE("instrument off: another instrument behind it plays the notes as if it were alone, on the path and in a rack's chain") {
  Song alone;
  const DeviceId synth = alone.head();
  const DeviceId op = alone.second("operator", 1);
  alone.active({synth}, true);
  const golden::Channels both = alone.play();  // (on, the Operator hears the synth)
  alone.remove(synth);
  REQUIRE(alone.head() == op);
  const golden::Channels want = alone.play();
  REQUIRE(db(peak(want)) > -20.0);
  CHECK(maxDiff(both, want) > 1e-2);
  Song s;
  s.second("operator", 1);
  s.active({s.head()}, false);
  CHECK(maxDiff(s.play(), want) <= 1e-6);
  s.second("utility", 2);  // (with an effect behind both, and a switched-off effect between them)
  CHECK(maxDiff(s.play(), want) <= 1e-6);
  s.active({s.second("utility", 1)}, false);
  CHECK(maxDiff(s.play(), want) <= 1e-6);

  // In a rack's chain: In → synth (off) → Operator.
  Song c, r;
  const DeviceId only = r.inChain(r.rack(1)[0], "operator", DeviceKind::Instrument);
  const golden::Channels inRack = r.play();
  REQUIRE(only.valid());
  REQUIRE(db(peak(inRack)) > -20.0);
  const DeviceId chain = c.rack(1)[0];
  const DeviceId first = c.inChain(chain, "wavetable_synth", DeviceKind::Instrument), next = c.add("operator", ops::kOffPath);
  REQUIRE(c.store.dispatch(SetDeviceGroup{next, chain}).ok());
  std::vector<Wire> out;
  for (const Wire& w : wiresOf(c.doc()))
    if (!w.fromNoteSource() && w.from == first && w.port != kGroupInPort) out.push_back(w);
  REQUIRE(out.size() == 1);
  REQUIRE(c.store.dispatch(RemoveWire{out[0].id}).ok());
  c.wire(first, "", next, "");
  Wire on = out[0];
  on.id = c.store.ids().wire();
  on.from = next;
  REQUIRE(c.store.dispatch(AddWire{on}).ok());
  CHECK(maxDiff(c.play(), inRack) > 1e-2);
  c.active({first}, false);
  CHECK(maxDiff(c.play(), inRack) <= 1e-6);
  CHECK(maxDiff(c.play(kFrames, true), inRack) <= 1e-6);
}

TEST_CASE("instrument off: one chain of a rack off leaves the other's sound; a user's own filter group with an Envelope hears "
          "silence, one that plays the note's pitch plays") {
  Song s;
  const std::vector<DeviceId> c = s.rack(2);
  for (const DeviceId x : c) s.inChain(x, "operator", DeviceKind::Instrument);
  s.add("utility");
  const golden::Channels two = s.play();
  s.active({c[1]}, false);
  const golden::Channels one = s.play();
  REQUIRE(db(peak(one)) > -20.0);
  CHECK(std::fabs(db(peak(two)) - db(peak(one)) - 6.02) < 0.05);
  s.active({c[1]}, true);
  s.active({c[0]}, false);  // (the chain on the path)
  CHECK(maxDiff(s.play(), one) <= 1e-6);

  Song f;
  const DeviceId synth = f.head(), g = ownGroup(f, "utility", "Gain", 1);
  CHECK(instrumentByContent(f.at().devices, *findDevice(f.doc(), g).device));  // (by the gate it follows alone)
  CHECK(db(peak(f.play())) > -40.0);
  f.active({synth}, false);
  CHECK(db(peak(f.play())) < kSilent);
  CHECK_FALSE(isInstrumentGroup(f.doc(), g));
  f.remove(synth);
  CHECK(db(peak(f.play())) < kSilent);

  Song o;
  const DeviceId was = o.head(), osc = ownGroup(o, "phase_acc", "Pitch", 1);
  o.active({was}, false);
  CHECK(isInstrumentGroup(o.doc(), osc));
  CHECK(db(peak(o.play())) > -20.0);
}

TEST_CASE("instrument off: a track without an instrument keeps what is on its notes; every node of a playing block with a display "
          "has an id of its own") {
  // An EQ on the notes: its display's taps stand beside its own release ramp (they asked for one id, and the song stopped
  // compiling).
  for (const char* key : {"eq", "eq_band", "multiband_split"}) {
    CAPTURE(std::string(key));
    Song e;
    const DeviceId gone = e.head(), x = e.second(key, 0);
    e.remove(gone);
    REQUIRE(e.head() == x);
    CHECK(isInstrumentGroup(e.doc(), x));
    const golden::Channels hz = e.play();
    CHECK(db(peak(hz)) > 40.0);  // (put there on purpose: the note's Hz)
    e.active({e.second("utility", 0)}, false);  // an effect that is off is no instrument: the notes pass it
    CHECK(maxDiff(e.play(), hz) == 0.0);
  }
}

TEST_CASE("instrument off: deleted with and without its cables, and everything undone and redone: what is behind plays with its instrument and is silent without") {
  Song s;
  const DeviceId synth = s.head();
  s.add("eq");
  s.add("lanes");
  s.add("merge");
  const golden::Channels with = s.play();
  REQUIRE(db(peak(with)) > -20.0);
  const auto undo = [&] { REQUIRE(s.store.undo()); };
  const auto redo = [&] { REQUIRE(s.store.redo()); };
  s.active({synth}, false);
  CHECK(db(peak(s.play())) < kSilent);
  undo();
  CHECK(maxDiff(s.play(), with) == 0.0);
  run(s.store, ops::deleteDevices(s.doc(), std::vector<DeviceId>{synth}));  // (Ctrl+Delete: the path stays open; Delete and Cut close it)
  CHECK(db(peak(s.play())) < kSilent);
  undo();
  CHECK(maxDiff(s.play(), with) == 0.0);
  s.remove(synth);
  CHECK(db(peak(s.play())) < kSilent);
  undo();
  CHECK(maxDiff(s.play(), with) == 0.0);
  redo();
  CHECK(db(peak(s.play())) < kSilent);
}

// ---- while it plays -----------------------------------------------------------------------------------------------------

namespace {
// The song through one link, a held key (played live on the armed track: `live`) or the drawn note; its instrument is switched
// off and on as the song runs.
struct Playing {
  Song& s;
  std::unique_ptr<app::ProjectLink> link;
  ListenerId sub{};
  std::vector<float> out;
  int64_t time = 0;
  Playing(Song& song, bool live) : s(song) {
    if (live) run(s.store, ops::armTrack(s.doc(), s.track, false));
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = false;
    c.sampleRate = kRate;
    auto l = app::ProjectLink::create(c, s.store.current());
    REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
    link = std::move(l.value());
    REQUIRE(link->waitForMetaTables());
    sub = s.store.subscribe([this](const StoreEvent& e) { link->onDocumentChange(e); });
    if (live) link->setLivePorts({"Test Port"}, {2.0f});
    link->play(0);
    if (live) key(0x90);
  }
  ~Playing() { s.store.unsubscribe(sub); }
  void key(uint8_t status) {
    engine::RawMidi m;
    m.status = status;
    m.d1 = 60;
    m.d2 = 100;
    REQUIRE(link->livePorts()->push(0, m));
  }
  void go(double seconds) {
    std::vector<float> l(kBlock), r(kBlock);
    for (uint32_t b = 0, n = static_cast<uint32_t>(seconds * kRate / kBlock); b < n; ++b) {
      float* ch[2] = {l.data(), r.data()};
      {
        RtScope rt;
        DenormalGuard dg;
        link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, time});
      }
      time += kBlock;
      link->collect();
      out.insert(out.end(), l.begin(), l.end());
    }
  }
  void active(DeviceId d, bool on) {
    s.active({d}, on);
    link->flush();
    CHECK(link->lastError().empty());
  }
};
}  // namespace

TEST_CASE("instrument off: switched off and on while a note is held, live and drawn: silence at once, no burst, no voice left, the "
          "next note as if nothing had been") {
  // Notes 0 … 0.95 s and 1.0 … 1.5 s; off at 0.4 s, on at 0.8 s (the first note still held).
  for (const bool live : {false, true})
    for (const char* behind : {"", "utility", "eq"}) {
      CAPTURE(live);
      CAPTURE(std::string(behind));
      const auto play = [&](bool switched) {
        Song s;
        const DeviceId synth = s.head();
        if (*behind != '\0') s.add(behind);
        const ClipId held = s.at().clips.front().clip->id;
        REQUIRE(s.store.dispatch(RemoveClip{s.track, held}).ok());
        const Ticks ms = kPpq / 500;  // (120 BPM)
        if (!live)
          REQUIRE(s.store.dispatch(AddClip{s.track, playback_fixture::clip(s.store.ids(), 0, 8 * kPpq,
                                                                           {playback_fixture::note(s.store.ids(), 0, 950 * ms, 0),
                                                                            playback_fixture::note(s.store.ids(), 1000 * ms, 500 * ms, 0)}, "Two")}).ok());
        Playing p(s, live);
        p.go(0.4);
        if (switched) p.active(synth, false);
        p.go(0.4);
        if (switched) p.active(synth, true);
        p.go(0.15);
        if (live) p.key(0x80);
        p.go(0.05);
        if (live) p.key(0x90);
        p.go(0.5);
        if (live) p.key(0x80);
        p.go(0.5);
        if (live) CHECK(p.link->engine().liveInput().heldNotes() == 0);
        return std::move(p.out);
      };
      const std::vector<float> want = play(false), got = play(true);
      REQUIRE(want.size() == got.size());
      const auto level = [](const std::vector<float>& x, double from, double to) {
        return db(peakOf(x, static_cast<size_t>(from * kRate), static_cast<size_t>(to * kRate)));
      };
      double worst = 0.0, jump = 0.0;  // (the next note from where the first one's release is over)
      for (size_t i = static_cast<size_t>(1.3 * kRate); i < got.size(); ++i)
        worst = std::max(worst, std::fabs(static_cast<double>(got[i]) - want[i]));
      for (size_t i = 1; i < static_cast<size_t>(1.0 * kRate); ++i)
        jump = std::max(jump, std::fabs(static_cast<double>(got[i]) - got[i - 1]));
      REQUIRE(level(want, 0.2, 0.4) > -20.0);
      CHECK(level(got, 0.42, 0.8) < kSilent);
      CHECK(level(got, 0.8, 1.0) <= level(want, 0.0, 0.8) + 0.1);  // (today: silence until the next note)
      CHECK(db(jump) <= level(want, 0.0, 0.8));  // the switch: at most the wave's own height
      CHECK(worst <= 1e-5);
      MESSAGE(std::string(live ? "key" : "drawn") << " " << std::string(behind) << ": the note " << level(want, 0.2, 0.4) << " dB, off "
              << level(got, 0.4, 0.42) << " then " << level(got, 0.42, 0.8) << " dB, on again " << level(got, 0.8, 0.95)
              << " dB, largest step " << db(jump) << " dB, the next note differs by " << worst);
    }
}
