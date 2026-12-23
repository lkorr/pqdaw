// RT.2 (docs/plans/RT.md "Lowering and engine"): recording from a track through the playback link. Track A is an audio
// track hearing device input 1 (Monitor In) through `latency(480)` then `tanh` — a latency-bearing block upstream of
// its last device. Track B records a cable onto its Audio In, captured at B's graph latency compensation only, so its
// take is on the song timeline:
//   - from A's last device: frame f of the take == what the master plays of A at f + 480 (A alone at the master: B
//     monitors Off), sample-aligned, ≤ 1e-6;
//   - from A's mixer out (Post Mixer): follows A's volume (−6 dB: the take is A's post, the master's A, and 10^(−6/20) of
//     the device's take);
//   - from A's source (Pre FX): the input itself, bit for bit at offset 0 (A's devices do not reach it);
//   - from a rack chain (A: latency → a rack whose chain holds tanh): the chain's output, aligned;
//   - Resampling (B monitoring In): the master without B — the take is half of what the master plays (A + B's monitor);
//   - Monitor Off / In / Auto with a cable: B adds nothing / A again / A again while armed (and nothing unarmed).
// Plus: two audio tracks merged into one unit (a sidechain cable) each hear their own Ext. In (the one-input-per-unit
// limit lifted). Every engine block runs under RtScope (the capture path included).
#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "playback_fixture.h"
#include "pq/app/project_link.h"
#include "pq/app/recording.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/document/audio_in.h"
#include "pq/document/modules_reverb.h"
#include "pq/document/racks.h"
#include "pq/media/wav_file.h"
#include "../support/blocks.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"

using namespace pq;
using namespace pq::doc;
using pq::app::LinkConfig;
using pq::app::ProjectLink;
namespace fs = std::filesystem;

namespace {

constexpr uint32_t kBlock = 64;
constexpr int64_t kLat = 480;

// Input channel c at engine frame n: distinct values, exact in float, small enough for tanh to stay far from flat.
float source(uint32_t c, int64_t n) {
  return (c == 0 ? 0.75f : -0.5f) * static_cast<float>((n % (1 << 16)) + 1) * (1.0f / static_cast<float>(1 << 16));
}

struct Rig {
  DocumentStore store{playback_fixture::unwiredDefaultProject()};
  std::unique_ptr<ProjectLink> link;
  ListenerId sub = 0;
  fs::path dir;
  int64_t time = 0;
  std::vector<float> l = std::vector<float>(kBlock), r = std::vector<float>(kBlock);
  std::vector<float> outL, outR;  // the master, every block run (index = engine frame)
  TrackId a, b;
  DeviceId lat, fx;

  Rig() {
    store.setDeviceLibrary(&playback_fixture::unitsLibrary());
    std::random_device rd;
    dir = fs::temp_directory_path() / ("pq_rt2_" + std::to_string(rd()));
  }
  ~Rig() {
    if (link) store.unsubscribe(sub);
    link.reset();
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  void apply(const Result<ops::Edit>& e) { test_blocks::dispatchEdit(store, e); }
  void dispatch(const Command& c) { REQUIRE(store.dispatch(c).ok()); }
  TrackId audioTrack(AudioInput in, const char* name) {
    auto t = ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, name);
    REQUIRE(t.ok());
    dispatch(t->command);
    const TrackId id = t->tracks.at(0);
    if (!in.none()) dispatch(SetTrackAudioInput{id, in});
    playback_fixture::wireSeries(store);
    return id;
  }
  // A (input 1, Monitor In, latency(480) → tanh unless `rack`: latency → a rack whose one chain holds tanh) and B.
  void build(bool rack = false) {
    a = audioTrack(AudioInput{0, 1}, "A");
    dispatch(SetTrackMonitor{a, MonitorMode::In});
    lat = test_blocks::appendAfter(store, a, "atom:latency");
    apply(ops::setDeviceSetting(*store.current(), lat, "frames", static_cast<double>(kLat)));
    if (rack) {
      auto e = ops::addRack(*store.current(), store.ids(), a, false);
      apply(e);
      const DeviceId chain = e->devices.at(0);
      REQUIRE(findRacks(*store.current(), *findTrackPtr(*store.current(), a)).at(0).chains.at(0).id == chain);
      apply(ops::addToChain(*store.current(), store.ids(), chain, "atom:tanh", DeviceKind::AudioEffect));
      fx = chain;
    } else {
      fx = test_blocks::appendAfter(store, a, "atom:tanh");
    }
    b = audioTrack(AudioInput{}, "B");
    dispatch(SetTrackMonitor{b, MonitorMode::Off});
  }
  void from(const AudioFrom& f, TrackId t = {}) {
    apply(ops::setAudioFrom(*store.current(), store.ids(), t.valid() ? t : b, f, &playback_fixture::unitsLibrary()));
  }
  void start(bool compileThread = false) {
    LinkConfig c;
    c.compileThread = compileThread;
    c.jit = false;
    c.sleepAfterMs = 0.0f;
    c.unsavedDir = (dir / "recorded").string();
    auto made = ProjectLink::create(c, store.current());
    REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
    link = std::move(made.value());
    link->setRecordStore(&store);
    sub = store.subscribe([this](const StoreEvent& e) { link->onDocumentChange(e); });
    link->flush();
  }
  void block() {
    std::vector<float> in0(kBlock), in1(kBlock);
    for (uint32_t f = 0; f < kBlock; ++f) {
      in0[f] = source(0, time + f);
      in1[f] = source(1, time + f);
    }
    const float* ins[2] = {in0.data(), in1.data()};
    float* outs[2] = {l.data(), r.data()};
    {
      RtScope rt;
      DenormalGuard dg;
      link->engine().process(engine::AudioBlock{ins, 2, outs, 2, kBlock, time});
    }
    outL.insert(outL.end(), l.begin(), l.end());
    outR.insert(outR.end(), r.begin(), r.end());
    time += kBlock;
  }
  void run(uint32_t blocks) {
    for (uint32_t k = 0; k < blocks; ++k) {
      block();
      if ((k & 15) == 15) (void)link->playhead();
      if ((k & 63) == 63) (void)link->recording().pump();
      if ((k & 255) == 255) link->collect();
    }
    (void)link->playhead();
  }
  // Records `blocks` blocks from song 0 on armed B; returns the take's channels and the engine frame recording began.
  std::vector<std::vector<float>> record(uint32_t blocks, int64_t& e0) {
    apply(ops::armTrack(*store.current(), b, true));
    link->flush();
    run(100);  // settled (the gains' smoothing, the monitor gate)
    return take(blocks, e0);
  }
  // ... with B as it is.
  std::vector<std::vector<float>> take(uint32_t blocks, int64_t& e0) {
    link->record(0);
    e0 = time;
    run(blocks);
    link->stop();
    run(4);
    REQUIRE(link->recordCommits() == 1);
    const Track* t = findTrackPtr(*store.current(), b);
    REQUIRE(t != nullptr);
    REQUIRE(t->clips.size() == 1);
    REQUIRE(t->clips[0].audio != nullptr);
    const AudioClip& c = *t->clips[0].audio;
    CHECK(c.start == 0);
    CHECK(c.contentStartFrame == 0.0);
    const SampleRef* s = findSample(*store.current(), c.sample);
    REQUIRE(s != nullptr);
    auto w = media::readWav(fs::path(std::u8string(reinterpret_cast<const char8_t*>(s->path.data()), s->path.size())));
    REQUIRE_MESSAGE(w.ok(), (w.ok() ? std::string() : w.error().message));
    REQUIRE(w.value().numChannels() == 2);
    return std::move(w.value().channels);
  }
};

// max |take[f] − scale · master[e0 + f + lag]| over the take's frames, per channel.
double worstVsMaster(const Rig& r, const std::vector<std::vector<float>>& take, int64_t e0, int64_t lag, double scale = 1.0) {
  double worst = 0.0;
  REQUIRE(!take[0].empty());
  for (size_t f = 0; f < take[0].size(); ++f) {
    const size_t k = static_cast<size_t>(e0 + lag) + f;
    if (k >= r.outL.size()) break;
    worst = std::max(worst, std::fabs(take[0][f] - scale * r.outL[k]));
    worst = std::max(worst, std::fabs(take[1][f] - scale * r.outR[k]));
  }
  return worst;
}

double rms(const std::vector<float>& x) {
  double s = 0.0;
  for (float v : x) s += static_cast<double>(v) * v;
  return std::sqrt(s / static_cast<double>(std::max<size_t>(1, x.size())));
}

}  // namespace

TEST_CASE("RT.2 recording from a track: A's last device (latency upstream), its mixer out (follows its volume), its "
          "source (ignores its devices), a rack chain — each take aligned to the song") {
  double deviceRms = 0.0;
  {  // A's last device: the master is A alone, 480 late; the take is it on the timeline.
    Rig r;
    r.build();
    r.from(AudioFrom::output(Wire{.from = r.fx}));
    r.start();
    int64_t e0 = 0;
    const auto take = r.record(1500, e0);
    CHECK(r.link->outputLatency() == static_cast<uint32_t>(kLat));
    CHECK(static_cast<int64_t>(take[0].size()) == 1500 * kBlock - kLat);  // the last 480 played were not captured yet
    CHECK(rms(take[0]) > 0.05);
    CHECK(worstVsMaster(r, take, e0, kLat) <= 1e-6);
    // Sample-aligned: one frame off is far from it.
    CHECK(worstVsMaster(r, take, e0, kLat + 1) > 1e-5);
    deviceRms = rms(take[0]);
  }
  {  // A's mixer out (Post Mixer) at −6 dB: its post, what the master plays of A.
    Rig r;
    r.build();
    r.dispatch(SetTrackVolume{r.a, -6.0f});
    r.from(AudioFrom::output(Wire{.mixerOut = r.a}));
    r.start();
    int64_t e0 = 0;
    const auto take = r.record(1500, e0);
    CHECK(worstVsMaster(r, take, e0, kLat) <= 1e-6);
    CHECK(rms(take[0]) / deviceRms == doctest::Approx(std::pow(10.0, -6.0 / 20.0)).epsilon(1e-3));
  }
  {  // A's source (Pre FX): the input as A hears it, before its latency and tanh: bit for bit, no offset.
    Rig r;
    r.build();
    r.from(AudioFrom::output(Wire{.noteSource = r.a}));
    r.start();
    int64_t e0 = 0;
    const auto take = r.record(800, e0);
    REQUIRE(static_cast<int64_t>(take[0].size()) == 800 * kBlock);
    for (size_t f = 0; f < take[0].size(); ++f) {
      if (take[0][f] != source(0, e0 + static_cast<int64_t>(f)) || take[1][f] != take[0][f]) FAIL("frame " << f << " differs");
    }
  }
  {  // A rack chain (latency → rack{tanh}): the chain's output, aligned (the rack is its only chain: the master's A).
    Rig r;
    r.build(true);
    r.from(AudioFrom::output(Wire{.from = r.fx}));
    r.start();
    int64_t e0 = 0;
    const auto take = r.record(1500, e0);
    CHECK(rms(take[0]) > 0.05);
    CHECK(worstVsMaster(r, take, e0, kLat) <= 1e-6);
  }
}

TEST_CASE("RT.2 Resampling records the master without the recording track (B monitoring In doubles A at the master)") {
  Rig r;
  r.build();
  r.from(AudioFrom::resampling());
  r.dispatch(SetTrackMonitor{r.b, MonitorMode::In});
  r.start();
  int64_t e0 = 0;
  const auto take = r.record(1500, e0);
  CHECK(r.link->outputLatency() == static_cast<uint32_t>(kLat));
  CHECK(rms(take[0]) > 0.05);
  // master = A + B's monitor of the take's signal = 2 · the take, aligned.
  CHECK(worstVsMaster(r, take, e0, kLat, 0.5) <= 1e-6);
}

TEST_CASE("BR22.Q Resampling: arming B changes no sample and no latency of what is heard; a take started at once has its "
          "first frames") {
  // The master has latency of its own: before, B read the second master although it did not play it, and what is heard
  // waited for that a second time (outputLatency 480 + 256 + 256), armed or not.
  constexpr int64_t kMasterLat = 256;
  auto build = [](Rig& r) {
    r.build();
    const TrackId master = r.store.current()->master->id;
    const DeviceId l = test_blocks::appendAfter(r.store, master, "atom:latency");
    r.apply(ops::setDeviceSetting(*r.store.current(), l, "frames", static_cast<double>(kMasterLat)));
  };
  Rig ref;
  build(ref);
  ref.start();
  ref.run(600);
  Rig r;
  build(r);
  r.from(AudioFrom::resampling());
  r.start();
  CHECK(r.link->outputLatency() == static_cast<uint32_t>(kLat + kMasterLat));
  r.run(100);
  r.apply(ops::armTrack(*r.store.current(), r.b, true));  // no flush, no block: Record right after the click on Arm
  int64_t e0 = 0;
  const auto take = r.take(500, e0);
  CHECK(e0 == 100 * kBlock);
  CHECK(r.link->outputLatency() == static_cast<uint32_t>(kLat + kMasterLat));
  CHECK(rms(take[0]) > 0.05);
  // From its first frame. (The second master began at Record, its frame 736 is the take's first: its gains' 2 ms smoothers
  // are 5e-4 from their values there and there within 300 frames. With a running output record() waits that out.)
  CHECK(worstVsMaster(r, take, e0, kLat + kMasterLat) <= 1e-4);
  auto settled = take;
  for (auto& c : settled) c.erase(c.begin(), c.begin() + 1000);
  CHECK(worstVsMaster(r, settled, e0 + 1000, kLat + kMasterLat) <= 1e-6);
  const size_t n = std::min(ref.outL.size(), r.outL.size());
  REQUIRE(n >= 600 * kBlock);
  size_t differ = 0;
  for (size_t i = 0; i < n; ++i) differ += ref.outL[i] != r.outL[i] || ref.outR[i] != r.outR[i] ? 1u : 0u;
  CHECK(differ == 0);
}

TEST_CASE("BR22.Q Resampling: with the output running, Record right after Arm waits for the second master: the take's first "
          "frame is what was heard") {
  Rig r;
  r.build();
  r.from(AudioFrom::resampling());
  r.start(true);
  std::atomic<bool> quit{false};
  std::atomic<int64_t> played{0};
  std::thread audio([&] {  // about real time; the only thread that touches outL / outR until it is joined
    while (!quit.load(std::memory_order_acquire)) {
      r.block();
      played.store(r.time, std::memory_order_release);
      std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
  });
  auto until = [&](int64_t frames) {
    while (played.load(std::memory_order_acquire) < frames) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  };
  until(100 * kBlock);
  r.apply(ops::armTrack(*r.store.current(), r.b, true));
  const auto t0 = std::chrono::steady_clock::now();
  r.link->record(0);
  const double waited = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  MESSAGE("record() after arming took " << waited << " ms");
  REQUIRE(r.link->engine().program() != nullptr);
  CHECK_FALSE(r.link->engine().program()->topologyPending());
  const int64_t asked = played.load(std::memory_order_acquire);
  for (int k = 0; k < 20; ++k) {
    until(asked + (k + 1) * 20 * kBlock);
    (void)r.link->recording().pump();
  }
  r.link->stop();
  until(played.load(std::memory_order_acquire) + 20 * kBlock);
  quit.store(true, std::memory_order_release);
  audio.join();
  (void)r.link->playhead();
  REQUIRE(r.link->recordCommits() == 1);
  const Track* t = findTrackPtr(*r.store.current(), r.b);
  REQUIRE(t->clips.size() == 1);
  const SampleRef* s = findSample(*r.store.current(), t->clips[0].audio->sample);
  REQUIRE(s != nullptr);
  auto w = media::readWav(fs::path(std::u8string(reinterpret_cast<const char8_t*>(s->path.data()), s->path.size())));
  REQUIRE(w.ok());
  const auto& take = w.value().channels;
  REQUIRE(take[0].size() > 10000);
  // Where the song began: the one frame of the (rising) input the take's 5000th is.
  size_t at = 0;
  for (size_t k = static_cast<size_t>(asked); k < r.outL.size(); ++k)
    if (std::fabs(r.outL[k] - take[0][5000]) < std::fabs(r.outL[at] - take[0][5000]) || at == 0) at = k;
  REQUIRE(at >= 5000);
  CHECK(worstVsMaster(r, take, static_cast<int64_t>(at) - 5000, 0) <= 1e-4);
}

TEST_CASE("BR22.Q Resampling: arming leaves a master that another track modulates in its unit, its delays running; its "
          "automation stays on its samples") {
  // Two ways it went wrong. A cable from A into a block on the master puts both in one unit, and the second master, which
  // reads the same cable, joined it: another member list, so a new unit with empty delay lines, or (aligned cables: two patches of
  // one name) no compile at all. And a lane took the earlier of the two masters' arrivals: with a latent B
  // the second one (it does not wait for B) is earlier.
  for (const bool cable : {false, true})
    for (const bool latentB : {false, true}) {
      CAPTURE(cable);
      CAPTURE(latentB);
      auto build = [&](Rig& r) {
        r.build();
        const TrackId master = r.store.current()->master->id;
        const DeviceId l = test_blocks::appendAfter(r.store, master, "atom:latency");
        r.apply(ops::setDeviceSetting(*r.store.current(), l, "frames", 2048.0));
        const DeviceId sum = test_blocks::appendAfter(r.store, master, "atom:add");
        if (cable) {
          Wire w;
          w.from = r.fx;
          w.to = sum;
          w.param = "b";
          r.apply(ops::connect(*r.store.current(), r.store.ids(), w));
        }
        if (latentB) {
          const DeviceId late = test_blocks::appendAfter(r.store, r.b, "atom:latency");
          r.apply(ops::setDeviceSetting(*r.store.current(), late, "frames", 1200.0));
        }
        auto lane = std::make_shared<AutomationLane>();
        lane->id = r.store.ids().lane();
        lane->param = ParamRef::track(ParamKind::TrackVolume, master);
        for (int k = 0; k < 24; ++k)  // a zigzag: any shift is heard anywhere
          lane->points.push_back({k * kPpq / 4, k % 2 == 0 ? 0.0f : -18.0f, 0.0f, r.store.ids().breakpoint()});
        r.dispatch(AddAutomationLane{master, lane});
        r.from(AudioFrom::resampling());
        r.start();
        r.link->play(0);
        r.run(200);
      };
      Rig ref, r;
      build(ref);
      build(r);
      ref.run(400);
      r.apply(ops::armTrack(*r.store.current(), r.b, true));
      r.link->flush();
      r.run(200);
      r.apply(ops::armTrack(*r.store.current(), r.b, false));
      r.link->flush();
      r.run(200);
      CHECK(r.link->stats().compileErrors == 0);
      // (A and the master in one unit and nothing beside them late: no plan, and the readout is 0; not this test's.)
      if (latentB || !cable) CHECK(r.link->outputLatency() == ref.link->outputLatency());
      REQUIRE(ref.outL.size() == r.outL.size());
      CHECK(rms(ref.outL) > 0.01);
      float worst = 0.0f;
      size_t first = 0;
      for (size_t i = 0; i < ref.outL.size(); ++i) {
        const float d = std::max(std::fabs(ref.outL[i] - r.outL[i]), std::fabs(ref.outR[i] - r.outR[i]));
        if (d > 1e-6f && first == 0) first = i;
        worst = std::max(worst, d);
      }
      CAPTURE(first);
      CHECK(worst <= 1e-6f);
    }
}

TEST_CASE("BR22.Q Resampling: a track disarmed in the middle of a take records on until Stop, as with every other source; "
          "then the second master goes") {
  Rig r;
  r.build();
  r.from(AudioFrom::resampling());
  r.start();
  r.apply(ops::armTrack(*r.store.current(), r.b, true));
  r.link->flush();
  r.run(100);
  r.link->record(0);
  const int64_t e0 = r.time;
  r.run(300);
  r.apply(ops::armTrack(*r.store.current(), r.b, false));
  r.link->flush();
  const size_t held = r.link->engine().program()->numUnits();
  r.run(500);
  r.link->stop();
  r.run(4);
  r.link->flush();
  r.run(4);
  CHECK(r.link->engine().program()->numUnits() == held - 2);  // the second master and the capture
  REQUIRE(r.link->recordCommits() == 1);
  const Track* t = findTrackPtr(*r.store.current(), r.b);
  REQUIRE(t->clips.size() == 1);
  const SampleRef* s = findSample(*r.store.current(), t->clips[0].audio->sample);
  REQUIRE(s != nullptr);
  auto w = media::readWav(fs::path(std::u8string(reinterpret_cast<const char8_t*>(s->path.data()), s->path.size())));
  REQUIRE(w.ok());
  CHECK(static_cast<int64_t>(w.value().channels[0].size()) == 800 * kBlock - kLat);
  CHECK(worstVsMaster(r, w.value().channels, e0, kLat) <= 1e-6);
}

TEST_CASE("BR22.Q Resampling: a Convolution Reverb on the master is an engine of its own for the take") {
  // R: the reverb. B monitors In, so it plays the take, R(A), and the master plays R(A + R(A)). With one engine for both
  // (a block is convolved once, the second reader gets the first one's output) the second master's wet sound was the
  // first one's: what B adds, out − R(A), was then its dry part alone, a copy of R(A) (or the take had B's reverb in it).
  auto build = [](Rig& r) {
    r.build();
    const TrackId master = r.store.current()->master->id;
    IdSource local;
    auto e = ops::pasteBlocks(*r.store.current(), r.store.ids(), master, convolutionBlocks(local));
    r.apply(e);
    r.apply(ops::insertOnPath(*r.store.current(), r.store.ids(), e->devices.at(0), 0));
  };
  Rig ref;  // R(A)
  build(ref);
  ref.start();
  REQUIRE(ref.link->waitForSamples());
  ref.run(1700);
  Rig r;
  build(r);
  r.from(AudioFrom::resampling());
  r.dispatch(SetTrackMonitor{r.b, MonitorMode::In});
  r.start();
  REQUIRE(r.link->waitForSamples());
  r.link->flush();
  int64_t e0 = 0;
  const auto take = r.record(1500, e0);
  CHECK(rms(take[0]) > 0.01);
  CHECK(worstVsMaster(ref, take, e0, r.link->outputLatency()) <= 1e-5);
  // What B adds is not a scaled R(A): the least-squares residual of it.
  double xx = 0.0, xy = 0.0, yy = 0.0;
  for (size_t i = static_cast<size_t>(e0); i < std::min(r.outL.size(), ref.outL.size()); ++i) {
    const double x = ref.outL[i], y = double{r.outL[i]} - ref.outL[i];
    xx += x * x;
    xy += x * y;
    yy += y * y;
  }
  REQUIRE(yy > 0.0);
  const double residual = std::sqrt(std::max(0.0, 1.0 - xy * xy / (xx * yy)));
  MESSAGE("what the recording track adds, the part that is not a copy of the take: " << residual);
  CHECK(residual > 0.01);
}

double peak(const std::vector<float>& x) {
  double p = 0.0;
  for (float v : x) p = std::max(p, static_cast<double>(std::fabs(v)));
  return p;
}

TEST_CASE("BR.Q a take recorded from a track's mixer has the source's mixer level: fader at -24 dB, peak 24 dB down") {
  // The ticket: "1 Audio" recorded "1 MIDI" (fader -24.7 dB) before its mixer and the take clipped. Audio From's
  // default is now the source's mixer (views: test_audio_from); here what that records.
  double pre = 0.0;
  {  // pre-fader: A's last device, the fader at -24 dB changes nothing in the take
    Rig r;
    r.build();
    r.dispatch(SetTrackVolume{r.a, -24.0f});
    r.from(AudioFrom::output(Wire{.from = r.fx}));
    r.start();
    int64_t e0 = 0;
    const auto take = r.record(1500, e0);
    pre = peak(take[0]);
    CHECK(pre > 0.3);
  }
  Rig r;
  r.build();
  r.dispatch(SetTrackVolume{r.a, -24.0f});
  r.dispatch(SetTrackMonitor{r.b, MonitorMode::Auto});  // (and Auto, armed: recorded, not played through — below)
  r.from(AudioFrom::output(Wire{.mixerOut = r.a}));
  r.start();
  int64_t e0 = 0;
  const auto take = r.record(1500, e0);
  CHECK(20.0 * std::log10(peak(take[0]) / pre) == doctest::Approx(-24.0).epsilon(0.002));
  CHECK(20.0 * std::log10(peak(take[1]) / pre) == doctest::Approx(-24.0).epsilon(0.002));
  // The master while it recorded is A alone (the take, aligned): armed B on Auto did not double it.
  CHECK(worstVsMaster(r, take, e0, kLat) <= 1e-6);
}

TEST_CASE("RT.2 / BR.Q monitor Off / In / Auto with a cable source: B adds nothing, A again, nothing under Auto (armed or not)") {
  // The reference: B Off for the whole run (the master is A alone).
  Rig ref;
  ref.build();
  ref.from(AudioFrom::output(Wire{.from = ref.fx}));
  ref.start();
  ref.run(4 * 400);
  Rig r;
  r.build();
  r.from(AudioFrom::output(Wire{.from = r.fx}));
  r.start();
  const MonitorMode modes[4] = {MonitorMode::Off, MonitorMode::In, MonitorMode::Auto, MonitorMode::Auto};
  // BR.Q (the user's call): an internal source is played through under In only — Auto, unarmed and then armed
  // (stopped), leaves the master A alone (it was 2.0 armed: the source doubled).
  const double want[4] = {1.0, 2.0, 1.0, 1.0};
  for (int k = 0; k < 4; ++k) {
    r.dispatch(SetTrackMonitor{r.b, modes[k]});
    if (k == 3) r.apply(ops::armTrack(*r.store.current(), r.b, true));
    r.link->flush();
    const size_t from = r.outL.size();
    r.run(400);
    double worst = 0.0;
    for (size_t i = from + 4000; i < r.outL.size(); ++i)  // past the gate's smoothing
      worst = std::max(worst, std::fabs(r.outL[i] - want[k] * ref.outL[i]));
    CAPTURE(k);
    CHECK(rms(std::vector<float>(ref.outL.begin() + static_cast<std::ptrdiff_t>(from), ref.outL.begin() + static_cast<std::ptrdiff_t>(from + 25600))) > 0.05);
    CHECK(worst <= 1e-6);
  }
}

TEST_CASE("RT.2 two audio tracks merged into one unit each hear their own Ext. In (no one-input-per-unit limit)") {
  Rig r;
  const TrackId x = r.audioTrack(AudioInput{0, 1}, "X");  // input 1
  const TrackId y = r.audioTrack(AudioInput{1, 1}, "Y");  // input 2
  r.dispatch(SetTrackMonitor{x, MonitorMode::In});
  r.dispatch(SetTrackMonitor{y, MonitorMode::In});
  const DeviceId add = test_blocks::appendAfter(r.store, y, "atom:add");
  // X's own signal into Y's add.b: a sidechain (merges X and Y into one unit). Y = in2 + in1, X = in1.
  Wire w;
  w.noteSource = x;
  w.to = add;
  w.param = "b";
  r.apply(ops::connect(*r.store.current(), r.store.ids(), w));
  r.start();
  REQUIRE(r.link->engine().program() != nullptr);
  CHECK(r.link->engine().program()->numUnits() == 2);  // {X, Y} and the master
  r.run(300);
  double worst = 0.0;
  for (size_t i = 4000; i < r.outL.size(); ++i) {
    const double want = 2.0 * source(0, static_cast<int64_t>(i)) + source(1, static_cast<int64_t>(i));
    worst = std::max(worst, std::fabs(r.outL[i] - want));
  }
  CHECK(worst <= 1e-6);
}

