// AQ (2026-12-22 audit): what every stock module costs at its default settings, through the playback path the app runs
// (doc::lower → ProjectLink → Engine, final JIT images), 256-frame engine blocks at 48 kHz:
//   play     ns per frame while a 3-note chord of the default instrument plays through it (an instrument module: 4 held
//            notes of its own), less the same track without it ("over base")
//   silent   the same track after the notes ended: ns per frame 3 s, 12 s and 40 s into the silence with the transport
//            running (a module that keeps its track awake shows here), and whether the track's unit was skipped as idle
//   ops      the schedule ops its presence adds, by stage kind (--ops), and with --dump DIR the schedule as text
// Every figure is the lowest of several windows (the machine is shared: a preempted window is dropped).
// Usage: pq_bench_module_cost [--only key[,key…]] [--dump DIR] [--block N] [--voices N]
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/file_io.h"
#include "pq/core/time.h"
#include "pq/document/commands.h"
#include "pq/document/devices.h"
#include "pq/document/drum_kit.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/lower.h"
#include "pq/document/main_path.h"
#include "pq/document/modules.h"
#include "pq/document/store.h"
#include "pq/engine/project_compile.h"
#include "pq/engine/wav_file.h"
#include "pq/graph/schedule.h"
#include "pq_bench.h"

using namespace pq;
using namespace pq::doc;

namespace {

constexpr double kRate = 48000.0;

[[noreturn]] void die(const std::string& m) {
  std::fprintf(stderr, "pq_bench_module_cost: %s\n", m.c_str());
  std::exit(5);
}

struct Proj {
  DocumentStore store;
  IdSource& ids = store.ids();

  ops::Edit run(const ops::EditResult& e) {
    if (!e.ok()) die("edit: " + e.error().message);
    if (const auto s = store.dispatch(e->command); !s.ok()) die("dispatch: " + s.error().message);
    return *e;
  }
  // `length`: how long the notes sound (the clip is 1000 beats).
  void notes(TrackId id, uint32_t voices, Ticks length, bool drum) {
    NoteClip c;
    c.id = ids.clip();
    c.start = 0;
    c.length = 1000 * kPpq;
    std::vector<Note> ns;
    for (uint32_t v = 0; v < voices; ++v) {
      Note n;
      n.id = ids.note();
      n.start = 0;
      n.length = length;
      n.pitch = tuning::PitchId::fromDegree(drum ? 36 - 60 + static_cast<int32_t>(v) : static_cast<int32_t>(v * 4), 0);
      n.velocity = 90.0f;
      ns.push_back(n);
    }
    c.notes = NoteSeq::fromNotes(std::move(ns)).value();
    if (!store.dispatch(AddClip{id, std::make_shared<const NoteClip>(std::move(c))}).ok()) die("clip");
  }
  // `hit`: a 0.5 s decaying hit (a drum pad's: the kit falls silent), else a 60 s tone (a held Sampler note).
  SampleId sample(bool hit) {
    auto make = [](const char* name, double seconds, double decay) {
      const std::filesystem::path p = std::filesystem::temp_directory_path() / name;
      std::vector<float> x(static_cast<size_t>(seconds * kRate));
      for (size_t i = 0; i < x.size(); ++i)
        x[i] = 0.3f * static_cast<float>(std::sin(0.0575958653 * static_cast<double>(i)) * std::exp(-decay * static_cast<double>(i) / kRate));
      if (!engine::writeWav(p, {x}, static_cast<uint32_t>(kRate)).ok()) die("wav");
      return p;
    };
    static const std::filesystem::path tone = make("pq_bench_module_cost_60s.wav", 60.0, 0.0);
    static const std::filesystem::path drumHit = make("pq_bench_module_cost_hit.wav", 0.5, 12.0);
    const std::filesystem::path& path = hit ? drumHit : tone;
    SampleRef s;
    s.id = ids.sample();
    s.path = utf8Of(path);
    s.size = std::filesystem::file_size(path);
    s.frames = static_cast<int64_t>((hit ? 0.5 : 60.0) * kRate);
    s.rate = kRate;
    s.channels = 1;
    s.displayName = "tone";
    if (!store.dispatch(Command{AddSample{s}}).ok()) die("sample");
    return s.id;
  }
  // A MIDI track playing `voices` notes for `length`, `mi` on it (null: the default instrument alone).
  void build(const ModuleInfo* mi, uint32_t voices, Ticks length) {
    const TrackId t = run(ops::createTrack(*store.current(), ids, TrackKind::Midi)).tracks.at(0);
    DeviceId mod;
    const bool drum = mi != nullptr && (mi->kind == ModuleKind::DrumSampler || mi->kind == ModuleKind::DrumMachine);
    if (mi != nullptr)
      mod = run(ops::addDevice(*store.current(), ids, t, std::string(kModuleItemPrefix) + std::string(mi->key),
                               mi->instrument ? DeviceKind::Instrument : DeviceKind::AudioEffect)).devices.at(0);
    if (mi != nullptr && mi->kind == ModuleKind::Sampler) (void)run(ops::setSamplerSample(*store.current(), mod, sample(false), std::nullopt, {}));
    if (drum)
      if (const std::optional<DrumKit> kit = drumKitOf(*store.current(), mod); kit.has_value()) {
        const SampleId s = sample(true);
        const std::vector<DrumPad> pads(kit->pads.begin(), kit->pads.end());
        for (const DrumPad& p : pads) (void)run(ops::setSamplerSample(*store.current(), p.sampler, s, std::nullopt, {}));
      }
    notes(t, voices, length, drum);
  }
};

struct Rig {
  std::unique_ptr<app::ProjectLink> link;
  uint32_t block;
  std::vector<float> l, r;
  int64_t time = 0;
  float peak = 0.0f;
  Rig(Proj& p, uint32_t blockFrames) : block(blockFrames), l(blockFrames), r(blockFrames) {
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.blockFrames = blockFrames;
    c.maxVoices = 64;
    c.jit = true;
    c.parallelMinMicros = 1000000000u;
    auto made = app::ProjectLink::create(c, p.store.current());
    if (!made.ok()) die(made.error().message);
    link = std::move(made.value());
    (void)link->waitForMetaTables();
    (void)link->waitForSamples(600.0);
    (void)link->waitForJit(600.0);
    // (stopped: the final JIT images are published into running blocks before anything is timed)
    for (int i = 0; i < 200000; ++i) {
      const app::JitStats js = link->jitStats();
      if (js.published + js.errors + js.stale >= js.wanted && js.refined + js.refineStale + js.refineErrors >= js.firstImages) break;
      run();
      if ((i & 63) == 63) (void)link->waitForJit(600.0);
    }
    const app::JitStats js = link->jitStats();
    if (js.errors + js.refineErrors + js.stale + js.refineStale != 0)
      std::fprintf(stderr, "  (JIT errors %llu, stale %llu, refine errors %llu, stale %llu)\n", static_cast<unsigned long long>(js.errors),
                   static_cast<unsigned long long>(js.stale), static_cast<unsigned long long>(js.refineErrors),
                   static_cast<unsigned long long>(js.refineStale));
    link->play(0);
  }
  void run() {
    float* ch[2] = {l.data(), r.data()};
    link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, block, time});
    time += block;
    link->collect();
  }
  void seconds(double s) {
    for (int64_t n = static_cast<int64_t>(s * kRate / block); n > 0; --n) run();
  }
  // The lowest cost per frame of `windows` windows of `blocks` blocks.
  double ns(int windows, int blocks) {
    double best = 1e30;
    peak = 0.0f;
    for (int w = 0; w < windows; ++w) {
      const uint64_t t0 = __rdtsc();
      for (int i = 0; i < blocks; ++i) run();
      best = std::min(best, static_cast<double>(__rdtsc() - t0) / bench::tscTicksPerNs() / (static_cast<double>(blocks) * block));
      for (uint32_t i = 0; i < block; ++i) peak = std::max({peak, std::fabs(l[i]), std::fabs(r[i])});
    }
    return best;
  }
  uint64_t idleBlocks() const {
    uint64_t n = 0;
    engine::ProjectProgram* p = link->engine().program();
    for (uint32_t u = 0; p != nullptr && u < p->numUnits(); ++u) n += p->unitStats(u).idleBlocks;
    return n;
  }
};

struct Counts {
  uint32_t global = 0, voice = 0, regions = 0, stages = 0;
  uint64_t globalState = 0, voiceState = 0;
};

// The unit schedules of the project (the interpreter's, front end only), summed; with `dump` written as text.
Counts schedules(const Proj& p, const std::string& dump) {
  Counts n;
  static const std::unique_ptr<DeviceLibrary> library = [] {
    auto l = loadDeviceLibrary("");
    if (!l.ok()) die(l.error().message);
    return std::move(l.value());
  }();
  const DeviceLibrary& lib = *library;
  LowerOptions lo;
  lo.library = &lib.library();
  lo.devices = &lib;
  uint32_t slot = 0;
  lo.slotOf = [&](TrackId) { return slot++; };
  auto low = lower(*p.store.current(), lo);
  if (!low.ok()) {
    std::fprintf(stderr, "  (lower: %s)\n", low.error().message.c_str());
    return n;
  }
  engine::ProjectCompileOptions o;
  o.sampleRate = kRate;
  o.maxBlockFrames = 256;
  engine::ProjectCompiler pc(o);
  if (auto b = pc.build(low->graph); !b.ok()) {
    std::fprintf(stderr, "  (compile: %s)\n", b.error().message.c_str());
    return n;
  }
  std::ofstream f;
  if (!dump.empty()) f.open(dump, std::ios::binary);
  for (uint32_t u = 0; u < pc.numUnits(); ++u) {
    const graph::Schedule& s = *pc.unit(u).schedule;
    n.stages += static_cast<uint32_t>(s.stages.size());
    n.regions += static_cast<uint32_t>(s.regions.size());
    n.globalState += s.state.globalBytes;
    n.voiceState += s.state.voiceBytes;
    (pc.unit(u).voices ? n.voice : n.global) += static_cast<uint32_t>(s.ops.size());
    if (f) f << "==== unit " << u << (pc.unit(u).voices ? " (voices)" : "") << "\n" << graph::dump(s, *pc.unit(u).typed) << "\n";
  }
  return n;
}

}  // namespace

int main(int argc, char** argv) {
  std::vector<std::string> only;
  std::string dump;
  uint32_t block = 256, voices = 3;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--only" && i + 1 < argc) {
      std::string s = argv[++i];
      for (size_t b = 0; b <= s.size();) {
        const size_t e = std::min(s.find(',', b), s.size());
        only.push_back(s.substr(b, e - b));
        b = e + 1;
      }
    } else if (a == "--dump" && i + 1 < argc) dump = argv[++i];
    else if (a == "--block" && i + 1 < argc) block = static_cast<uint32_t>(std::atoi(argv[++i]));
    else if (a == "--voices" && i + 1 < argc) voices = static_cast<uint32_t>(std::atoi(argv[++i]));
    else die("unknown option " + a);
  }
  if (!dump.empty()) std::filesystem::create_directories(dump);
  DenormalGuard dg;
  (void)bench::raisePriority();
  struct Row {
    double play = 0.0, s3 = 0.0, s12 = 0.0, s40 = 0.0;
    float peak = 0.0f, silentPeak = 0.0f;
    bool idle = false;
    Counts n;
  };
  auto measure = [&](const ModuleInfo* mi, const std::string& name) {
    Row r;
    {
      Proj p;
      p.build(mi, mi != nullptr && mi->instrument ? 4 : voices, 1000 * kPpq);
      r.n = schedules(p, dump.empty() ? std::string() : dump + "/" + name + ".txt");
      Rig rig(p, block);
      rig.seconds(2.0);
      r.play = rig.ns(60, 40);
      r.peak = rig.peak;
    }
    {
      Proj p;
      p.build(mi, mi != nullptr && mi->instrument ? 4 : voices, kPpq);
      Rig rig(p, block);
      rig.seconds(0.5 + 3.0);
      r.s3 = rig.ns(20, 40);  // (4.3 s)
      rig.seconds(4.0);
      r.s12 = rig.ns(20, 40);
      rig.seconds(24.0);
      const uint64_t i0 = rig.idleBlocks();
      r.s40 = rig.ns(20, 40);
      r.silentPeak = rig.peak;
      r.idle = rig.idleBlocks() > i0;
    }
    return r;
  };
  const Row base = measure(nullptr, "base");
  std::printf("base (default instrument, %u notes): play %.1f ns/frame; silent +3 s %.1f, +12 s %.1f, +40 s %.1f\n", voices, base.play, base.s3,
              base.s12, base.s40);
  std::printf("%-22s %8s %8s | %7s %7s %7s %5s | %6s %7s %8s | %s\n", "module", "play", "over", "sil+3", "sil+12", "sil+40", "idle", "ops",
              "regions", "state B", "peak");
  for (const ModuleInfo& mi : moduleInfos()) {
    if (!only.empty() && std::find(only.begin(), only.end(), std::string(mi.key)) == only.end()) continue;
    const Row r = measure(&mi, std::string(mi.key));
    std::printf("%-22s %8.1f %8.1f | %7.1f %7.1f %7.1f %5s | %6u %7u %8llu | %.3f / %.1e%s\n", std::string(mi.key).c_str(), r.play,
                mi.instrument ? r.play : r.play - base.play, r.s3, r.s12, r.s40, r.idle ? "yes" : "NO",
                r.n.global + r.n.voice, r.n.regions, static_cast<unsigned long long>(r.n.globalState + r.n.voiceState),
                static_cast<double>(r.peak), static_cast<double>(r.silentPeak), mi.instrument ? "  (instrument)" : "");
    std::fflush(stdout);
  }
  return 0;
}
