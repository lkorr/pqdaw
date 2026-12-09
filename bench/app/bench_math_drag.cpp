// PF.9 (bug 2026-12-08_20-53-17): the ticket's project — a 16-voice Basic Synth (Wavetable in Shape mode with a Fold
// knob) into a Math module holding a hand-built band-pass (tests/app/fixtures/mx16_bandpass) — through the playback path
// the app runs (ProjectLink with its compile thread, table builder and JIT workers; an "audio thread" that renders 256
// frames every 5.33 ms as a device does; this thread as the UI, dispatching the drag's commands).
//   steady/…   ns per engine block, back to back (% of a core at 48 kHz), by number of held voices and fold
//   drag/…     the Fold knob (or a cutoff / Q dial) moved at 100 Hz for 3 s: per wake-up cost (median / p99 / max
//              against the 5.33 ms period), structural compiles, JIT images, tables built, and the rendered output's
//              continuity (blocks that are silent although their neighbours are not; the largest sample step)
// PQ_BENCH_PROJECT=<folder>: another project folder (the ticket's own). PQ_BENCH_WAV=<file prefix>: the drag rows write
// what they rendered. Usage: pq_bench_math_drag [runner options].
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "pq/app/project_link.h"
#include "pq/compile/compile.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/time.h"
#include "pq/document/commands.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"
#include "pq/engine/wav_file.h"
#include "pq_bench.h"

#include <windows.h>

using namespace pq;
using namespace pq::doc;

namespace {

constexpr double kRate = 48000.0;
constexpr uint32_t kBlock = 64;
constexpr TrackId kTrack{7063};
constexpr DeviceId kWavetable{7092}, kCutoff{7111}, kQ{7137};

std::string projectDir() {
  if (const char* e = std::getenv("PQ_BENCH_PROJECT"); e != nullptr && *e != '\0') return e;
  return (std::filesystem::path(PQ_TEST_DATA_DIR) / "app" / "fixtures" / "mx16_bandpass").string();
}

// PQ_BENCH_DUMP=1: every unit schedule the link compiles, printed (regions, ops with their operands).
Result<std::unique_ptr<engine::ProgramImage>> dumpingBackend(void*, const graph::Schedule& s, uint32_t maxBlockFrames, uint32_t maxVoiceGroups,
                                                             const engine::Resources* resources) {
  static const engine::UnitBackend inner = compile::jitUnitBackend(false);  // lint-static-ok: a bench
  std::string out = "SCHEDULE: " + std::to_string(s.ops.size()) + " ops, " + std::to_string(s.ramps.size()) + " ramps\n";
  auto operand = [](const graph::Operand& o) {
    const char k = o.kind == graph::Operand::Kind::Buffer ? 'b' : o.kind == graph::Operand::Kind::Param ? 'p' :
                   o.kind == graph::Operand::Kind::Const ? 'c' : o.kind == graph::Operand::Kind::External ? 'x' : '-';
    return std::string(1, k) + std::to_string(o.index);
  };
  for (const graph::Region& r : s.regions) {
    char head[160];
    std::snprintf(head, sizeof head, "  region stage %u %s %s x%u sub %u: %u ops\n", r.stage,
                  r.kind == graph::RegionKind::Control ? "CONTROL" : r.kind == graph::RegionKind::Block ? "BLOCK" : "LOOP",
                  r.poly == graph::Poly::Voice ? "voice" : "global", static_cast<unsigned>(r.factor), r.subBlock, r.numOps);
    out += head;
    for (uint32_t i = r.firstOp; i < r.firstOp + r.numOps; ++i) {
      const graph::Op& op = s.ops[i];
      out += "    ";
      out += op.kind == graph::OpKind::Kernel ? dsp::kernelInfo(op.kernel).name : op.kind == graph::OpKind::Broadcast ? "<broadcast>" :
             op.kind == graph::OpKind::Reduce ? "<reduce>" : op.kind == graph::OpKind::Send ? "<send>" : "<plugin>";
      out += " (";
      for (uint32_t j = 0; j < op.numIn; ++j) out += (j ? " " : "") + operand(s.operands[op.firstOperand + j]);
      out += ") -> (";
      for (uint32_t j = 0; j < op.numOut; ++j) out += (j ? " " : "") + operand(s.operands[op.firstOperand + op.numIn + j]);
      out += ")\n";
    }
  }
  std::fputs(out.c_str(), stdout);
  return inner.fn(inner.user, s, maxBlockFrames, maxVoiceGroups, resources);
}

struct Rig {
  DocumentStore store;
  ListenerId sub{};
  std::unique_ptr<app::ProjectLink> link;
  std::vector<float> l, r;
  int64_t time = 0;

  Rig(uint32_t voices, double fold, bool compileThread) : l(kBlock), r(kBlock) {
    if (!openProject(projectDir(), store).ok()) {
      std::fprintf(stderr, "cannot open %s\n", projectDir().c_str());
      std::exit(3);
    }
    if (voices != 0) {
      NoteClip c;
      c.id = store.ids().clip();
      c.start = 0;
      c.length = 1000 * kPpq;
      std::vector<Note> notes;
      for (uint32_t v = 0; v < voices; ++v) {
        Note n;
        n.id = store.ids().note();
        n.start = 0;
        n.length = 1000 * kPpq;
        n.pitch = tuning::PitchId::fromDegree(static_cast<int32_t>((v * 5) % 36) - 12, 0);
        n.velocity = 90.0f;
        notes.push_back(n);
      }
      c.notes = NoteSeq::fromNotes(std::move(notes)).value();
      if (!store.dispatch(AddClip{kTrack, std::make_shared<const NoteClip>(std::move(c))}).ok()) std::exit(6);
    }
    if (!store.dispatch(SetDeviceParam{kWavetable, "fold", fold}).ok()) std::exit(6);
    app::LinkConfig c;
    c.compileThread = compileThread;
    c.sleepAfterMs = 0.0f;
    c.blockFrames = kBlock;
    c.jit = true;
    if (const char* e = std::getenv("PQ_BENCH_DUMP"); e != nullptr && *e != '\0') c.jitBackend = engine::UnitBackend{&dumpingBackend, nullptr, nullptr};
    auto made = app::ProjectLink::create(c, store.current());
    if (!made.ok()) {
      std::fprintf(stderr, "%s\n", made.error().message.c_str());
      std::exit(3);
    }
    link = std::move(made.value());
    sub = store.subscribe([this](const StoreEvent& e) { link->onDocumentChange(e); });
    (void)link->waitForSamples();
    (void)link->waitForMetaTables();
    link->setLoop(views::TransportLoop{0, 60 * kPpq, true});
    link->play(0);
    for (int i = 0; i < 400000; ++i) {
      const app::JitStats js = link->jitStats();
      if (js.published + js.errors + js.stale >= js.wanted && js.refined + js.refineStale + js.refineErrors >= js.firstImages) break;
      run();
    }
    link->collect();
    for (uint32_t i = 0; i < 48000 / kBlock; ++i) run();
  }
  ~Rig() { store.unsubscribe(sub); }
  void run() {
    float* ch[2] = {l.data(), r.data()};
    link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, time});
    time += kBlock;
  }
  float peak() const {
    float m = 0.0f;
    for (uint32_t i = 0; i < kBlock; ++i) m = std::max({m, std::fabs(l[i]), std::fabs(r[i])});
    return m;
  }
};

void steady(bench::Runner& runner, uint32_t voices, double fold) {
  char name[96];
  std::snprintf(name, sizeof name, "steady/%u voices fold %.3f", voices, fold);
  runner.add(name, [=, n = std::string(name)](bench::Context& c) {
    Rig rig(voices, fold, false);
    float peak = 0.0f;
    const bench::Stats s = c.measure([&] {
      rig.run();
      peak = std::max(peak, rig.peak());
    }, 1, "ns/block");
    std::printf("  %-36s %8.3f ns/frame  %6.2f %% of a core  (out peak %.3f)\n", n.c_str(), s.medianNs / kBlock,
                100.0 * s.medianNs / (1e9 * kBlock / kRate), static_cast<double>(peak));
  });
}

void drag(bench::Runner& runner, const char* what, DeviceId device, const char* param, double lo, double hi, uint32_t voices) {
  char name[96];
  std::snprintf(name, sizeof name, "drag/%s %u voices", what, voices);
  runner.add(name, [=, n = std::string(name)](bench::Context& c) {
    Rig rig(voices, 0.2, true);
    constexpr uint32_t kWakes = 563;  // 3 s of 5.33 ms periods
    constexpr uint32_t kPerWake = 4;
    std::vector<double> wakeNs(kWakes);
    std::vector<float> out(static_cast<size_t>(kWakes) * kPerWake * kBlock);
    std::atomic<bool> go{false}, done{false};
    const uint64_t compiles0 = rig.link->compilesPublished();
    const app::JitStats j0 = rig.link->jitStats();
    const auto t0 = rig.link->metaTableStats();
    std::thread audio([&] {
      DenormalGuard dg;
      SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
      const double nsPerTick = 1.0 / bench::tscTicksPerNs();
      HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /* high resolution */, TIMER_ALL_ACCESS);
      LARGE_INTEGER due;
      due.QuadPart = -53333;
      while (!go.load()) Sleep(1);
      for (uint32_t w = 0; w < kWakes; ++w) {
        if (timer != nullptr && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, 100);
        else Sleep(5);
        const uint64_t a = bench::rdtsc();
        for (uint32_t i = 0; i < kPerWake; ++i) {
          rig.run();
          std::copy(rig.l.begin(), rig.l.end(), out.begin() + (static_cast<size_t>(w) * kPerWake + i) * kBlock);
        }
        wakeNs[w] = static_cast<double>(bench::rdtsc() - a) * nsPerTick;
      }
      if (timer != nullptr) CloseHandle(timer);
      done.store(true);
    });
    go.store(true);
    uint32_t edits = 0;
    while (!done.load()) {  // the UI: one value per 10 ms, a triangle over [lo, hi] every second
      const double ph = std::fmod(edits * 0.01, 1.0);
      const double v = lo + (hi - lo) * (ph < 0.5 ? 2.0 * ph : 2.0 - 2.0 * ph);
      (void)rig.store.dispatch(SetDeviceParam{device, param, v});
      ++edits;
      rig.link->collect();
      Sleep(10);
    }
    audio.join();
    rig.link->flush();
    const app::JitStats j1 = rig.link->jitStats();
    const auto t1 = rig.link->metaTableStats();
    // Continuity: 64-frame blocks that are silent between sounding ones; the largest step between two samples.
    uint32_t silent = 0;
    float step = 0.0f, peak = 0.0f;
    const size_t blocks = out.size() / kBlock;
    auto blockPeak = [&](size_t b) {
      float m = 0.0f;
      for (uint32_t i = 0; i < kBlock; ++i) m = std::max(m, std::fabs(out[b * kBlock + i]));
      return m;
    };
    for (size_t b = 1; b + 1 < blocks; ++b)
      if (blockPeak(b) < 1e-6f && (blockPeak(b - 1) > 1e-3f || blockPeak(b + 1) > 1e-3f)) ++silent;
    for (size_t i = 1; i < out.size(); ++i) {
      step = std::max(step, std::fabs(out[i] - out[i - 1]));
      peak = std::max(peak, std::fabs(out[i]));
    }
    if (const char* wav = std::getenv("PQ_BENCH_WAV"); wav != nullptr && *wav != '\0') {
      std::string leaf;
      for (const char ch : n) leaf += (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ? ch : '-';
      (void)engine::writeWav(std::string(wav) + leaf + ".wav", {out}, static_cast<uint32_t>(kRate));
    }
    const bench::Stats s = bench::summarize(std::vector<double>(wakeNs.begin() + 20, wakeNs.end()));
    c.record(s, "ns/wake");
    std::printf("  %-28s wake (256 frames / 5.33 ms): median %6.2f %%  p99 %6.2f %%  max %6.2f %% of the period; %u edits, "
                "%llu compiles, %llu JIT images, %llu tables built (max %.1f ms); silent blocks %u, largest step %.3f (peak %.3f)\n",
                n.c_str(), 100.0 * s.medianNs / 5333333.0, 100.0 * s.p99Ns / 5333333.0, 100.0 * s.maxNs / 5333333.0, edits,
                static_cast<unsigned long long>(rig.link->compilesPublished() - compiles0),
                static_cast<unsigned long long>(j1.wanted - j0.wanted), static_cast<unsigned long long>(t1.built - t0.built),
                t1.maxBuildMs, silent, static_cast<double>(step), static_cast<double>(peak));
  });
}

}  // namespace

engine::UnitBackend benchDumpBackend() {
  const char* e = std::getenv("PQ_BENCH_DUMP");
  return e != nullptr && *e != 0 ? engine::UnitBackend{&dumpingBackend, nullptr, nullptr} : engine::UnitBackend{};
}
void addBandRows(bench::Runner& runner);  // bench_math_band.cpp

int main(int argc, char** argv) {
  DenormalGuard dg;
  bench::Runner runner("pq_bench_math_drag");
  for (const uint32_t v : {0u, 1u, 16u})
    for (const double f : {0.0, 0.205}) steady(runner, v, f);
  for (const uint32_t v : {1u, 16u}) {
    drag(runner, "fold", kWavetable, "fold", 0.0, 0.5, v);
    drag(runner, "cutoff dial", kCutoff, "value", 0.1, 0.6, v);
    drag(runner, "q dial", kQ, "value", 0.0, 0.5, v);
  }
  addBandRows(runner);
  return runner.main(argc, argv);
}
