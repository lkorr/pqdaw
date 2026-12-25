// SW.B5 (RT audit by coverage): every stock module (pq/document/modules.h moduleInfos), and each of its stock presets
// (the Reverb's Room / Hall / Plate, the Convolution Reverb's built-in IRs, the Stereo Imager's curves), played through
// the real lowering and the link on the 2-thread chaos pool (threshold 0, 0 … 20 µs injected before each task), every
// block under RtScope with the allocation trap and the SW.B4 lock / wait / syscall / raw-heap trap on, on every audio
// thread (the calling thread and the pool's worker): zero violations of either kind, every output sample finite and no
// block the engine had to clear (EngineStats::nonFiniteBlocks). A violation names the module, the preset and the call.
//
// The rig: three MIDI tracks (their default instrument) playing two short notes (degree k, and key 36 for a drum pad)
// with the module after the instrument; an instrument module replaces the default instrument. Three tracks so the
// pool's worker thread runs the module too (every render checks it ran tasks there). The Sampler and the Drum Sampler /
// Drum Machine (pad 0) get a short decaying sine sample, so their voices play. Interpreter for every module and preset;
// the JIT for every module at its default preset.
#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <functional>
#include <mutex>
#include <numbers>
#include <optional>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "playback_fixture.h"
#include "pq/app/project_link.h"
#include "pq/core/alloc_trap.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/file_io.h"
#include "pq/core/parallel_test.h"
#include "pq/core/rt_scope.h"
#include "pq/document/drum_kit.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_imager.h"
#include "pq/document/modules_reverb.h"
#include "pq/document/main_path.h"
#include "pq/document/store.h"
#include "pq/engine/wav_file.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

using namespace pq;
using namespace pq::doc;
namespace fs = std::filesystem;

namespace {

constexpr uint32_t kBlock = 64;
constexpr double kRate = 48000.0;
constexpr uint32_t kBlocks = 1500;  // 2 s: both notes (at beats 0 and 1, 120 BPM) and their tails

// Violations from any thread (the pool's worker too: the test main's handler would fail the case from that thread,
// without the module's name). Test code: the handler's state is process-wide by design.
struct Audit {
  std::atomic<uint64_t> count{0};
  std::mutex m;
  std::string first;
};
Audit* gAudit = nullptr;

void onViolation(const alloc_trap::Violation& v) noexcept {
  if (gAudit == nullptr) return;
  if (gAudit->count.fetch_add(1, std::memory_order_relaxed) != 0) return;
  char msg[1024];
  alloc_trap::describe(v, msg, sizeof msg);
  std::lock_guard lock(gAudit->m);  // (the handler runs with the trap suspended)
  gAudit->first = msg;
}

struct RenderAudit {
  uint64_t violations = 0;
  std::string first;
  uint64_t nonFiniteSamples = 0, nonFiniteBlocks = 0;
  uint64_t helperTasks = 0;  // tasks the pool's worker thread ran (its RT path was audited too)
  double peak = 0.0;
};

// A 0.3 s decaying 440 Hz sine, mono.
std::vector<float> pluck() {
  std::vector<float> x(static_cast<size_t>(0.3 * kRate));
  for (size_t i = 0; i < x.size(); ++i) {
    const double t = static_cast<double>(i) / kRate;
    x[i] = static_cast<float>(0.5 * std::exp(-12.0 * t) * std::sin(2.0 * std::numbers::pi * 440.0 * t));
  }
  return x;
}

struct Rig {
  DocumentStore store;
  fs::path dir;
  std::vector<DeviceId> mods;  // the module on each track

  void run(const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
  }

  // Three tracks with the module: three units ready together each block, so with the random ready order the pool's
  // worker runs the module's code too (one track alone is one task, which the caller mostly takes itself).
  static constexpr int kTracks = 3;
  explicit Rig(const ModuleInfo& mi) : dir(fs::temp_directory_path() / ("pq_sw_b5_" + std::string(mi.key))) {
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    store.setDeviceLibrary(&playback_fixture::unitsLibrary());
    const bool samples = mi.kind == ModuleKind::Sampler || mi.kind == ModuleKind::DrumSampler || mi.kind == ModuleKind::DrumMachine;
    const SampleId sample = samples ? addSample() : SampleId{};
    for (int k = 0; k < kTracks; ++k) {
      auto t = ops::createTrack(*store.current(), store.ids(), TrackKind::Midi, {}, "Synth " + std::to_string(k));
      run(t);
      const TrackId track = t->tracks.at(0);
      DeviceId mod;
      if (mi.instrument) {  // the module is the instrument
        std::vector<DeviceId> heads;
        for (const Device* d : mainPath(*store.current(), *findTrackPtr(*store.current(), track)).blocks) heads.push_back(d->id);
        if (!heads.empty()) run(ops::deleteDevices(*store.current(), heads));
        mod = test_blocks::addModule(store, track, mi.key, 0);
      } else {  // (wired onto the path: one that gives no sound would stand beside it unplayed)
        mod = test_blocks::appendAfter(store, track, std::string(kModuleItemPrefix) + std::string(mi.key));
      }
      mods.push_back(mod);
      IdSource& ids = store.ids();
      const std::vector<Note> ns = {playback_fixture::note(ids, 0, kPpq / 4, k),
                                    playback_fixture::note(ids, kPpq, kPpq / 4, 36 - 60)};  // a drum kit's pad 0
      REQUIRE(store.dispatch(AddClip{track, playback_fixture::clip(ids, 0, 2 * kPpq, ns, "Notes")}).ok());
      // The sample where the module plays one.
      if (mi.kind == ModuleKind::Sampler) run(ops::setSamplerSample(*store.current(), mod, sample, std::nullopt, {}));
      if (mi.kind == ModuleKind::DrumSampler || mi.kind == ModuleKind::DrumMachine) {
        const std::optional<DrumKit> kit = drumKitOf(*store.current(), mod);
        REQUIRE_MESSAGE(kit.has_value(), "no drum kit in " << mi.name);
        REQUIRE_FALSE(kit->pads.empty());
        run(ops::setSamplerSample(*store.current(), kit->pads.front().sampler, sample, std::nullopt, {}));
      }
    }
  }
  ~Rig() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  SampleId addSample() {
    const std::vector<float> mono = pluck();
    const fs::path p = dir / "pluck.wav";
    REQUIRE(engine::writeWav(p, {mono}, static_cast<uint32_t>(kRate)).ok());
    SampleRef s;
    s.id = store.ids().sample();
    s.path = utf8Of(p);
    s.size = fs::file_size(p);
    s.frames = static_cast<int64_t>(mono.size());
    s.rate = kRate;
    s.channels = 1;
    s.displayName = "pluck";
    REQUIRE(store.dispatch(Command{AddSample{s}}).ok());
    return s.id;
  }

  RenderAudit render(bool jit) {
    // The 2-thread chaos pool, explicitly (whatever the executable's default delay).
    const ParallelTestDefault chaos{2u, 20u};
    ScopedParallelTestDefault scoped(&chaos);
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = jit;
    c.sampleRate = kRate;
    auto l = app::ProjectLink::create(c, store.current());
    REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
    app::ProjectLink& link = **l;
    REQUIRE(link.waitForSamples(60.0));
    REQUIRE(link.waitForMetaTables());
    if (jit) REQUIRE(link.waitForJit(180.0));
    link.play(0);
    Audit audit;
    gAudit = &audit;
    const alloc_trap::Handler prev = alloc_trap::setHandler(&onViolation);
    // The audit sees what it should: an allocation, a free and a lock inside an RtScope (then forgotten).
    const uint64_t calls0 = alloc_trap::callViolationCount();
    {
      RtScope rt;
      delete new int(1);  // NOLINT: the deliberate violation
      SRWLOCK lock = SRWLOCK_INIT;
      AcquireSRWLockExclusive(&lock);
      ReleaseSRWLockExclusive(&lock);
    }
    REQUIRE(audit.count.load() >= 3);
    REQUIRE(alloc_trap::callViolationCount() > calls0);
    audit.count.store(0);
    {
      std::lock_guard lock(audit.m);
      audit.first.clear();
    }
    RenderAudit r;
    std::vector<float> L(kBlock), R(kBlock);
    int64_t t = 0;
    for (uint32_t b = 0; b < kBlocks; ++b) {
      float* ch[2] = {L.data(), R.data()};
      {
        RtScope rt;
        DenormalGuard dg;
        link.engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, t});
      }
      t += kBlock;
      for (uint32_t i = 0; i < kBlock; ++i)
        for (const float v : {L[i], R[i]}) {
          if (!std::isfinite(v)) ++r.nonFiniteSamples;
          else r.peak = std::max(r.peak, static_cast<double>(std::fabs(v)));
        }
    }
    alloc_trap::setHandler(prev);
    gAudit = nullptr;
    r.violations = audit.count.load();
    {
      std::lock_guard lock(audit.m);
      r.first = audit.first;
    }
    r.nonFiniteBlocks = link.engine().nonFiniteBlocks();
    if (const engine::AudioWorkers* w = link.engine().workers(); w != nullptr) r.helperTasks = w->stats().helperTasks;
    CHECK(link.lastError().empty());
    return r;
  }
};

void check(const RenderAudit& r, const std::string& what) {
  CHECK_MESSAGE(r.violations == 0, what << ": " << r.violations << " RT violation(s), the first: " << r.first);
  CHECK_MESSAGE(r.nonFiniteSamples == 0, what << ": " << r.nonFiniteSamples << " non-finite output samples");
  CHECK_MESSAGE(r.nonFiniteBlocks == 0, what << ": " << r.nonFiniteBlocks << " blocks cleared as non-finite");
  CHECK_MESSAGE(r.peak < 64.0, what << ": peak " << r.peak);
}

// Each preset of a module (the default preset first), applied with the edit the face makes.
struct Preset {
  std::string name;
  std::function<void(Rig&)> apply;  // null: as built
};
std::vector<Preset> presetsOf(const ModuleInfo& mi) {
  std::vector<Preset> v{{"default", nullptr}};
  if (mi.kind == ModuleKind::Reverb)
    for (const ReverbPreset p : {ReverbPreset::Room, ReverbPreset::Hall, ReverbPreset::Plate})
      v.push_back({std::string(reverbPreset(p).name), [p](Rig& r) {
                     for (const DeviceId m : r.mods) r.run(ops::setReverb(*r.store.current(), r.store.ids(), m, ops::ReverbChange{p, std::nullopt}));
                   }});
  if (mi.kind == ModuleKind::Convolution)
    for (uint32_t k = 1; k <= dsp::kConvBuiltinCount; ++k)
      v.push_back({"IR " + std::to_string(k), [k](Rig& r) {
                     for (const DeviceId m : r.mods) r.run(ops::setConvolutionPreset(*r.store.current(), m, static_cast<dsp::ConvBuiltin>(k)));
                   }});
  if (mi.kind == ModuleKind::StereoImager)
    for (uint32_t k = 0; k < kImagerPresetCount; ++k)
      v.push_back({std::string(imagerPresetName(static_cast<ImagerPreset>(k))), [k](Rig& r) {
                     for (const DeviceId m : r.mods) r.run(ops::setImagerPreset(*r.store.current(), m, static_cast<ImagerPreset>(k)));
                   }});
  return v;
}

}  // namespace

TEST_CASE("SW.B5 every stock module and each of its presets plays RT-clean on the chaos pool: no allocation, lock, "
          "wait or syscall on any audio thread, finite output (interpreter)" * doctest::test_suite("slow")) {
  REQUIRE(alloc_trap::installed());
  REQUIRE(alloc_trap::callsTrapped());
  uint32_t renders = 0, onWorker = 0;
  for (const ModuleInfo& mi : moduleInfos()) {
    for (const Preset& p : presetsOf(mi)) {
      const std::string what = std::string(mi.name) + " (" + p.name + ")";
      CAPTURE(what);
      Rig rig(mi);
      if (p.apply) p.apply(rig);
      const RenderAudit r = rig.render(false);
      check(r, what);
      if (r.helperTasks > 0) ++onWorker;
      ++renders;
    }
  }
  MESSAGE(renders << " renders, " << onWorker << " with tasks on the pool's worker thread");
  CHECK(onWorker == renders);
  CHECK(renders > moduleInfos().size());
}

TEST_CASE("SW.B5 every stock module plays RT-clean on the chaos pool (JIT)" * doctest::test_suite("slow")) {
  REQUIRE(alloc_trap::installed());
  REQUIRE(alloc_trap::callsTrapped());
  for (const ModuleInfo& mi : moduleInfos()) {
    const std::string what = std::string(mi.name) + " (JIT)";
    CAPTURE(what);
    Rig rig(mi);
    const RenderAudit r = rig.render(true);
    check(r, what);
    CHECK_MESSAGE(r.helperTasks > 0, what << ": no task ran on the pool's worker");
  }
}
