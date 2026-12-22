// MT.0 (docs/plans/MT.md, docs/reviews/MT-measure.md): what the multithreaded engine could gain, measured on the engine
// as it is (no engine change). Per project:
//   - the cost of every unit's image per engine block (rdtsc around ProgramImage::process: every image is wrapped by
//     this bench's UnitBackend, so neither ProjectProgram nor ProjectLink is touched), how often it ran (idle units
//     skip), the voice groups it ran with, and the rest of the block (Engine, Timeline, the hook, meters, runUnit's own
//     bookkeeping and the VoiceEngine's host work: "residual", modelled as serial);
//   - the unit dependency edges, found at run time: unit A → unit B when one of B's input pointers (ProcessContext::in)
//     is one of A's output pointers (the buses live at fixed addresses; a PDC delay line in between hides the edge);
//   - each unit's regions (CostMeter, T4.5: ns per region, a fused JIT chain as one) and their data dependencies, from
//     the schedule (true dependencies: last writer of every buffer an op reads, ops sharing a state entry, sends to one
//     bus; feedback SCCs are Loop regions already, so atomic);
//   - the critical path and a list schedule (critical-path first) at 1 / 2 / 4 / 7 workers of three task graphs:
//     (a) one task per unit (MT.1), (b) + a voice stage split into one task per occupied voice group (MT.2),
//     (c) + every unit's global stages split into its region DAG (MT.3). Each task pays --task-ns, each parallel block
//     --sync-ns (from pq_bench_mt_dispatch).
//   - voices/…: one Operator track with 1, 2, 4, 8, 9, 16 held notes: the image's cost and its occupied groups
//     (PERF-2026-11-09 §11: does a group holding one voice cost a full group?).
// Projects: fixture (tests/engine/project_fixture.h: 30 FM tracks x 28 effects, sidechain + modulation merges, held
// chords), 64x8 (64 default-instrument MIDI tracks, one note each, 8 returns: bench_playback's mixer/64x8 notes),
// op16 (one Operator track, 16 held voices), op16x4 (16 Operator tracks x 4 voices), reverb16 (a 3-note default
// instrument → Utility → Reverb Hall at 16 lanes), user (--user DIR: a saved project as it is; user+note: with one
// held note added on its first MIDI track; user-busy: idle units off). Ship build. Usage:
//   pq_bench_mt_units [--only NAME[,NAME…]] [--block N] [--rounds R] [--blocks B] [--user DIR] [--task-ns X]
//                     [--sync-ns X] [--sync2-ns X] [--no-pin] [--regions]   (--regions: print the biggest unit's top regions)
#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <numeric>
#include <queue>
#include <string>
#include <unordered_map>
#include <vector>

#include <intrin.h>

#include "../../tests/engine/project_fixture.h"
#include "pq/app/project_link.h"
#include "pq/compile/compile.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/time.h"
#include "pq/document/commands.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/main_path.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"
#include "pq/engine/inspect.h"
#include "pq/engine/note_list.h"
#include "pq/engine/project_compile.h"
#include "pq/engine/project_program.h"
#include "pq/jit/compiler.h"
#include "pq_bench.h"

using namespace pq;
using namespace pq::doc;
namespace g = pq::graph;
namespace e = pq::engine;

namespace {

constexpr double kRate = 48000.0;
constexpr uint32_t kNoIdx = 0xFFFFFFFFu;

double nsPerTick() {
  static const double v = 1.0 / bench::tscTicksPerNs();
  return v;
}

// ---- the schedule's region graph ------------------------------------------------------------------------------------

struct RegionInfo {
  uint32_t stage = 0;  // Schedule::stages position
  bool voice = false;
  g::RegionKind kind = g::RegionKind::Block;
  uint32_t ops = 0;
  std::vector<uint32_t> deps;  // earlier regions it reads from (true dependencies)
};

void analyse(const g::Schedule& s, std::vector<RegionInfo>& regions) {
  regions.assign(s.regions.size(), {});
  for (uint32_t p = 0; p < s.stages.size(); ++p)
    for (uint32_t r = s.stages[p].firstRegion; r < s.stages[p].firstRegion + s.stages[p].numRegions && r < regions.size(); ++r) {
      regions[r].stage = p;
      regions[r].voice = s.stages[p].poly != g::Poly::Global;
    }
  std::vector<uint32_t> lastWriter(s.buffers.size(), kNoIdx);
  std::unordered_map<uint32_t, uint32_t> lastState, lastSend;
  for (uint32_t r = 0; r < s.regions.size(); ++r) {
    const g::Region& R = s.regions[r];
    RegionInfo& ri = regions[r];
    ri.kind = R.kind;
    ri.ops = R.numOps;
    auto dep = [&](uint32_t q) {
      if (q != kNoIdx && q != r) ri.deps.push_back(q);
    };
    for (uint32_t o = R.firstOp; o < R.firstOp + R.numOps && o < s.ops.size(); ++o) {
      const g::Op& op = s.ops[o];
      for (const g::Operand& in : s.inputs(op))
        if (in.kind == g::Operand::Kind::Buffer && in.index < lastWriter.size()) dep(lastWriter[in.index]);
      if (op.state != g::kNone) {
        if (auto it = lastState.find(op.state); it != lastState.end()) dep(it->second);
        lastState[op.state] = r;
      }
      if (op.kind == g::OpKind::Send) {
        if (auto it = lastSend.find(op.resource); it != lastSend.end()) dep(it->second);
        lastSend[op.resource] = r;
      }
      for (const g::Operand& out : s.outputsOf(op))
        if (out.kind == g::Operand::Kind::Buffer && out.index < lastWriter.size()) lastWriter[out.index] = r;
    }
    std::sort(ri.deps.begin(), ri.deps.end());
    ri.deps.erase(std::unique(ri.deps.begin(), ri.deps.end()), ri.deps.end());
  }
}

// ---- the wrapped images ---------------------------------------------------------------------------------------------

struct Rec {
  // Written on the compile thread before the image is published.
  uint32_t ops = 0, maxGroups = 0;
  bool hasVoice = false;
  std::vector<RegionInfo> regions;
  std::unique_ptr<e::CostMeter> meter;
  // The bench's audio thread.
  uint64_t cycles = 0, calls = 0, groups = 0, lanes = 0;
  uint64_t lastBlock = ~0ull;
  uint32_t order = 0;
  bool captured = false;
  std::vector<const float*> ins, outs;
  // Results.
  e::CostMeter::Reading reading;
  bool haveReading = false;
  double nsPerBlock = 0.0, duty = 0.0, avgGroups = 0.0, avgLanes = 0.0;
};

std::mutex gRecsMutex;
std::vector<std::shared_ptr<Rec>> gRecs;
bool gCapture = false;
uint64_t gBlock = 0;
uint32_t gOrder = 0;

class TimingImage final : public e::ProgramImage {
public:
  TimingImage(std::unique_ptr<e::ProgramImage> inner, std::shared_ptr<Rec> rec) : inner_(std::move(inner)), rec_(std::move(rec)) {}
  void process(e::ProcessContext& ctx) noexcept override {
    Rec& r = *rec_;
    if (r.lastBlock != gBlock) {
      r.lastBlock = gBlock;
      r.order = gOrder++;
    }
    if (gCapture && !r.captured) {  // (allocates: only in the capture block, outside every timed one)
      r.captured = true;
      r.ins.assign(ctx.in, ctx.in + ctx.numIn);
      r.outs.assign(ctx.out, ctx.out + ctx.numOut);
    }
    const uint64_t t0 = __rdtsc();
    inner_->process(ctx);
    r.cycles += __rdtsc() - t0;
    ++r.calls;
    if (ctx.voices != nullptr)
      for (uint32_t k = 0; k < ctx.voices->numGroups; ++k)
        if (const uint32_t m = ctx.voices->groups[k].laneMask; m != 0) {
          ++r.groups;
          r.lanes += static_cast<uint64_t>(std::popcount(m));
        }
  }
  const g::StateLayout& stateLayout() const noexcept override { return inner_->stateLayout(); }
  const e::ImageInterface& io() const noexcept override { return inner_->io(); }
  e::StateArena stateArena() noexcept override { return inner_->stateArena(); }
  uint64_t rejectedBlocks() const noexcept override { return inner_->rejectedBlocks(); }
  const e::SleepStats* sleepStats() const noexcept override { return inner_->sleepStats(); }
  // The link binds its own cost meter to every image; this one keeps the bench's (bound at wrap time).
  bool bindInspect(const e::InspectBinding&) override { return false; }
  const e::CostMeter* boundMeter() const noexcept override { return inner_->boundMeter(); }

private:
  std::unique_ptr<e::ProgramImage> inner_;
  std::shared_ptr<Rec> rec_;
};

std::unique_ptr<e::ProgramImage> wrap(std::unique_ptr<e::ProgramImage> img, const g::Schedule& s, uint32_t groups) {
  auto rec = std::make_shared<Rec>();
  rec->ops = static_cast<uint32_t>(s.ops.size());
  rec->maxGroups = groups;
  rec->hasVoice = img->io().hasVoiceStages;
  analyse(s, rec->regions);
  rec->meter = std::make_unique<e::CostMeter>(std::max<uint32_t>(4096, static_cast<uint32_t>(s.regions.size()) + 16));
  rec->meter->setEnabled(false);
  (void)img->bindInspect(e::InspectBinding{{}, rec->meter.get()});
  {
    std::lock_guard lock(gRecsMutex);
    gRecs.push_back(rec);
  }
  return std::make_unique<TimingImage>(std::move(img), std::move(rec));
}

struct Wrapped {
  e::UnitBackend inner;
};

Result<std::unique_ptr<e::ProgramImage>> wrapFn(void* user, const g::Schedule& s, uint32_t maxBlock, uint32_t groups,
                                                const e::Resources* res) {
  const e::UnitBackend& in = static_cast<Wrapped*>(user)->inner;
  auto made = in.fn(in.user, s, maxBlock, groups, res);
  if (!made.ok()) return made;
  return wrap(std::move(made.value()), s, groups);
}

Result<std::unique_ptr<e::ProgramImage>> wrapQuick(void* user, const g::Schedule& s, uint32_t maxBlock, uint32_t groups,
                                                   const e::Resources* res, bool* refine) {
  const e::UnitBackend& in = static_cast<Wrapped*>(user)->inner;
  auto made = in.quick(in.user, s, maxBlock, groups, res, refine);
  if (!made.ok()) return made;
  return wrap(std::move(made.value()), s, groups);
}

e::UnitBackend wrapBackend(e::UnitBackend inner) {
  static std::vector<std::unique_ptr<Wrapped>> keep;  // (one per rig; lives to the end of the process)
  keep.push_back(std::make_unique<Wrapped>(Wrapped{inner}));
  e::UnitBackend b;
  b.fn = &wrapFn;
  b.user = keep.back().get();
  if (inner.quick != nullptr) b.quick = &wrapQuick;
  return b;
}

// ---- rigs -------------------------------------------------------------------------------------------------------------

struct Rig {
  virtual ~Rig() = default;
  virtual void process() = 0;
  uint32_t block = 64;
};

struct LinkRig final : Rig {
  std::unique_ptr<app::ProjectLink> link;
  std::vector<float> l, r;
  int64_t time = 0;
  LinkRig(const Snapshot& s, uint32_t blockFrames, bool idleUnits) : l(blockFrames), r(blockFrames) {
    block = blockFrames;
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.blockFrames = blockFrames;
    c.maxVoices = 64;
    c.jit = true;
    c.idleUnits = idleUnits;
    c.jitBackend = wrapBackend(compile::jitUnitBackend(true));
    auto made = app::ProjectLink::create(c, s);
    if (!made.ok()) {
      std::fprintf(stderr, "%s\n", made.error().message.c_str());
      std::exit(3);
    }
    link = std::move(made.value());
    (void)link->waitForSamples();
    (void)link->waitForMetaTables();
    link->setLoop(views::TransportLoop{0, 60 * kPpq, true});
    link->play(0);
    for (int i = 0; i < 400000; ++i) {
      const app::JitStats js = link->jitStats();
      if (js.published + js.errors + js.stale >= js.wanted && js.refined + js.refineStale + js.refineErrors >= js.firstImages) break;
      process();
    }
    link->collect();
    const app::JitStats js = link->jitStats();
    if (js.errors != 0) std::fprintf(stderr, "  (%llu JIT errors: those units are interpreted, unmeasured)\n", static_cast<unsigned long long>(js.errors));
  }
  void process() override {
    float* ch[2] = {l.data(), r.data()};
    link->engine().process(e::AudioBlock{nullptr, 0, ch, 2, block, time});
    time += block;
  }
};

Result<std::unique_ptr<e::ProgramImage>> fixtureJit(void* user, const g::Schedule& s, uint32_t maxBlock, uint32_t groups,
                                                    const e::Resources* res) {
  jit::CompileOptions o;
  o.maxBlockFrames = maxBlock;
  o.maxVoiceGroups = groups;
  o.resources = res;
  return static_cast<jit::Compiler*>(user)->compile(s, o);
}

struct FixtureRig final : Rig {
  std::unique_ptr<project_fixture::Project> proj;
  std::unique_ptr<jit::Compiler> jit;
  std::unique_ptr<e::ProjectCompiler> compiler;
  std::vector<std::unique_ptr<e::NoteListSource>> notes;
  std::unique_ptr<e::ProjectProgram> program;
  std::vector<float> l, r;
  int64_t time = 0;
  explicit FixtureRig(uint32_t blockFrames) : l(blockFrames), r(blockFrames) {
    block = blockFrames;
    const project_fixture::Options fo{30, 28, 3, 5};
    proj = project_fixture::makeProject(fo);
    if (!proj) std::exit(10);
    auto jc = jit::Compiler::create();
    if (!jc.ok()) std::exit(11);
    jit = std::move(jc.value());
    e::ProjectCompileOptions o;
    o.sampleRate = kRate;
    o.maxBlockFrames = blockFrames;
    o.voice.maxVoices = 8;
    o.voice.silenceDb = -300.0f;
    o.backend = wrapBackend(e::UnitBackend{&fixtureJit, jit.get()});
    compiler = std::make_unique<e::ProjectCompiler>(o);
    auto b = compiler->build(proj->graph);
    if (!b.ok()) {
      std::fprintf(stderr, "%s\n", b.error().message.c_str());
      std::exit(12);
    }
    e::ProjectConfig pc;
    pc.sampleRate = kRate;
    pc.maxBlockFrames = blockFrames;
    pc.numOut = 2;
    for (uint32_t k = 0; k < fo.numTracks; ++k) {  // bench_project's chords (every track its own)
      const float base = 110.0f * (1.0f + 0.125f * static_cast<float>(k % 8));
      notes.push_back(std::make_unique<e::NoteListSource>(std::vector<e::TimedNote>{
          {0, 48000LL * 600, base, 0.8f, 0.5f}, {0, 48000LL * 600, base * 1.25f, 0.7f, 0.5f}, {0, 48000LL * 600, base * 1.5f, 0.6f, 0.5f}}));
      pc.eventSources.push_back(notes.back()->source());
    }
    auto prog = e::ProjectProgram::create(pc, b.value().layout);
    if (!prog.ok()) std::exit(13);
    program = std::move(prog.value());
    for (uint32_t u = 0; u < b.value().images.size(); ++u)
      if (!program->publish(u, std::move(b.value().images[u])).ok()) std::exit(14);
  }
  void process() override {
    float* outs[2] = {l.data(), r.data()};
    e::AudioBlock ab;
    ab.out = outs;
    ab.numOut = 2;
    ab.frames = block;
    ab.frameTime = time;
    program->process(ab);
    time += block;
  }
};

// ---- document projects ------------------------------------------------------------------------------------------------

struct Proj {
  DocumentStore store;
  IdSource& ids = store.ids();
  ops::Edit run(const ops::EditResult& ed) {
    if (!ed.ok()) {
      std::fprintf(stderr, "edit: %s\n", ed.error().message.c_str());
      std::exit(5);
    }
    if (!store.dispatch(ed->command).ok()) std::exit(5);
    return *ed;
  }
  void notes(TrackId id, uint32_t voices) {
    NoteClip c;
    c.id = ids.clip();
    c.start = 0;
    c.length = 1000 * kPpq;
    std::vector<Note> ns;
    for (uint32_t v = 0; v < voices; ++v) {
      Note n;
      n.id = ids.note();
      n.start = 0;
      n.length = 1000 * kPpq;
      n.pitch = tuning::PitchId::fromDegree(static_cast<int32_t>((v * 5) % 36) - 12, 0);
      n.velocity = 90.0f;
      ns.push_back(n);
    }
    c.notes = NoteSeq::fromNotes(std::move(ns)).value();
    if (!store.dispatch(AddClip{id, std::make_shared<const NoteClip>(std::move(c))}).ok()) std::exit(6);
  }
  TrackId midi(const char* instrument, uint32_t voices) {
    const TrackId id = run(ops::createTrack(*store.current(), ids, TrackKind::Midi)).tracks.at(0);
    if (instrument[0] != '\0') (void)run(ops::addDevice(*store.current(), ids, id, instrument, DeviceKind::Instrument));
    if (voices != 0) notes(id, voices);
    return id;
  }
  DeviceId fx(TrackId track, const char* module) {
    return run(ops::addDevice(*store.current(), ids, track, module, DeviceKind::AudioEffect)).devices.at(0);
  }
};

// bench_playback's mixer/<T>x<R> notes: T default-instrument tracks with one held note each, R returns.
void mixer(Proj& p, uint32_t tracks, uint32_t returns) {
  Batch b{"bench", {}};
  for (uint32_t r = 0; r < returns; ++r)
    b.commands.push_back(AddTrack{std::make_shared<const Track>(makeTrack(p.ids.track(), TrackKind::Return, "R")), {}, kAppend});
  if (!p.store.dispatch(b).ok()) std::exit(2);
  for (uint32_t t = 0; t < tracks; ++t) {
    const TrackId id = p.run(ops::createTrack(*p.store.current(), p.ids, TrackKind::Midi)).tracks.at(0);
    NoteClip c;
    c.id = p.ids.clip();
    c.start = 0;
    c.length = 1000 * kPpq;
    Note n;
    n.id = p.ids.note();
    n.start = 0;
    n.length = 1000 * kPpq;
    n.pitch = tuning::PitchId::fromDegree(static_cast<int32_t>(t % 12), 0);
    n.velocity = 90.0f;
    c.notes = NoteSeq::fromNotes({n}).value();
    if (!p.store.dispatch(AddClip{id, std::make_shared<const NoteClip>(std::move(c))}).ok()) std::exit(2);
  }
}

// ---- measuring --------------------------------------------------------------------------------------------------------

struct Options {
  uint32_t block = 64;
  int rounds = 5;
  int blocks = 2000;
  double taskNs = 0.0;   // per task (pop + run + successor decrements)
  double syncNs = 0.0;   // per parallel block (counter reset, roots, join)
  double sync2Ns = -1.0; // a second sync cost for the summary (e.g. workers parked and woken every block)
  bool regions = false;
};

void resetRecs() {
  std::lock_guard lock(gRecsMutex);
  for (auto& r : gRecs) r->cycles = r->calls = r->groups = r->lanes = 0;
}

std::vector<std::shared_ptr<Rec>> liveRecs() {
  std::lock_guard lock(gRecsMutex);
  std::vector<std::shared_ptr<Rec>> v;
  for (auto& r : gRecs)
    if (r->calls > 0) v.push_back(r);
  std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a->order < b->order; });
  return v;
}

// A task graph; node 0 … in topological order by construction (edges only to later nodes).
struct Graph {
  std::vector<double> cost;
  std::vector<uint8_t> real;  // 0: a join point (no worker, no overhead)
  std::vector<std::vector<uint32_t>> succ;
  uint32_t add(double c, bool isReal = true) {
    cost.push_back(c);
    real.push_back(isReal ? 1 : 0);
    succ.emplace_back();
    return static_cast<uint32_t>(cost.size() - 1);
  }
  void edge(uint32_t a, uint32_t b) { succ[a].push_back(b); }
  size_t tasks() const { return static_cast<size_t>(std::count(real.begin(), real.end(), uint8_t{1})); }
};

struct Sched {
  double makespan = 0.0, critical = 0.0, work = 0.0;
};

// Critical-path-first list scheduling on P workers (a task costs cost + taskNs; joins cost nothing).
Sched listSchedule(const Graph& gr, uint32_t P, double taskNs) {
  const size_t n = gr.cost.size();
  std::vector<double> c(n), bl(n, 0.0);
  for (size_t i = 0; i < n; ++i) c[i] = gr.real[i] ? gr.cost[i] + (P > 1 ? taskNs : 0.0) : 0.0;
  // Kahn's order (the graph is built in topological order, but do not rely on it).
  std::vector<uint32_t> indeg(n, 0), topo;
  for (size_t i = 0; i < n; ++i)
    for (uint32_t s : gr.succ[i]) ++indeg[s];
  std::vector<uint32_t> work;
  for (uint32_t i = 0; i < n; ++i)
    if (indeg[i] == 0) work.push_back(i);
  std::vector<uint32_t> deg = indeg;
  while (!work.empty()) {
    const uint32_t i = work.back();
    work.pop_back();
    topo.push_back(i);
    for (uint32_t s : gr.succ[i])
      if (--deg[s] == 0) work.push_back(s);
  }
  for (size_t k = topo.size(); k-- > 0;) {
    const uint32_t i = topo[k];
    double m = 0.0;
    for (uint32_t s : gr.succ[i]) m = std::max(m, bl[s]);
    bl[i] = c[i] + m;
  }
  Sched out;
  for (size_t i = 0; i < n; ++i) {
    out.critical = std::max(out.critical, bl[i]);
    out.work += c[i];
  }
  // Event simulation.
  auto cmp = [&](uint32_t a, uint32_t b) { return bl[a] < bl[b]; };
  std::priority_queue<uint32_t, std::vector<uint32_t>, decltype(cmp)> ready(cmp);
  using Ev = std::pair<double, uint32_t>;
  std::priority_queue<Ev, std::vector<Ev>, std::greater<Ev>> running;
  deg = indeg;
  double t = 0.0;
  uint32_t idle = P;
  std::vector<uint32_t> zero;  // joins ready now
  auto release = [&](uint32_t i) {
    if (gr.real[i]) ready.push(i);
    else zero.push_back(i);
  };
  for (uint32_t i = 0; i < n; ++i)
    if (indeg[i] == 0) release(i);
  size_t done = 0;
  while (done < n) {
    while (!zero.empty()) {
      const uint32_t i = zero.back();
      zero.pop_back();
      ++done;
      for (uint32_t s : gr.succ[i])
        if (--deg[s] == 0) release(s);
    }
    while (idle > 0 && !ready.empty()) {
      const uint32_t i = ready.top();
      ready.pop();
      running.push({t + c[i], i});
      --idle;
    }
    if (!zero.empty()) continue;
    if (running.empty()) break;
    const Ev ev = running.top();
    running.pop();
    t = ev.first;
    ++idle;
    ++done;
    for (uint32_t s : gr.succ[ev.second])
      if (--deg[s] == 0) release(s);
  }
  out.makespan = t;
  return out;
}

enum class Split { Units, VoiceGroups, Regions };

// The unit's cost over its parts (from its CostMeter reading, scaled to the unmetered cost): adds its nodes to `gr`
// between `start` and `end`.
void addUnit(Graph& gr, const Rec& r, Split split, uint32_t block, uint32_t start, uint32_t end) {
  const double C = r.nsPerBlock;
  const uint32_t G = std::max<uint32_t>(1, static_cast<uint32_t>(std::lround(r.avgGroups)));
  if (split == Split::Units || !r.haveReading || r.reading.regionNsPerFrame.size() != r.regions.size()) {
    const uint32_t u = gr.add(C);
    gr.edge(start, u);
    gr.edge(u, end);
    return;
  }
  const size_t n = r.regions.size();
  std::vector<double> rc(n, 0.0);
  double sum = 0.0;
  for (size_t i = 0; i < n; ++i) {
    rc[i] = r.reading.regionNsPerFrame[i] * block;
    sum += rc[i];
  }
  const double total = std::max(r.reading.totalNsPerFrame * block, sum);
  const double scale = total > 0.0 ? C / total : 0.0;
  const double host = (total - sum) * scale;  // the image's own work around its regions (params, ramps, sleep, groups)
  // Timing units: a fused chain counts at its first region; its members follow it (consecutive).
  std::vector<uint32_t> unitOf(n);
  for (size_t i = 0; i < n; ++i) unitOf[i] = i < r.reading.units.size() ? r.reading.units[i] : static_cast<uint32_t>(i);
  const uint32_t head = gr.add(host);
  gr.edge(start, head);
  if (split == Split::VoiceGroups) {
    // Stages in a chain; a voice stage as G parallel tasks.
    uint32_t prev = head;
    uint32_t stages = 0;
    for (const RegionInfo& ri : r.regions) stages = std::max(stages, ri.stage + 1);
    std::vector<double> sc(stages, 0.0);
    std::vector<uint8_t> sv(stages, 0);
    for (size_t i = 0; i < n; ++i) {
      sc[r.regions[i].stage] += rc[i] * scale;
      sv[r.regions[i].stage] = r.regions[i].voice ? 1 : 0;
    }
    for (uint32_t s = 0; s < stages; ++s) {
      if (sc[s] <= 0.0) continue;
      if (sv[s] && G > 1) {
        const uint32_t join = gr.add(0.0, false);
        for (uint32_t k = 0; k < G; ++k) {
          const uint32_t t = gr.add(sc[s] / G);
          gr.edge(prev, t);
          gr.edge(t, join);
        }
        prev = join;
      } else {
        const uint32_t t = gr.add(sc[s]);
        gr.edge(prev, t);
        prev = t;
      }
    }
    gr.edge(prev, end);
    return;
  }
  // Regions: one node per timing unit of a global stage; one group of G tasks per voice stage (its regions per group).
  // Pass 1: costs per node.
  std::vector<double> nodeCost;
  std::vector<int64_t> nodeStage;  // −1 global; else the voice stage
  std::vector<uint32_t> repr(n);
  std::unordered_map<uint32_t, uint32_t> voiceRepr;
  for (size_t i = 0; i < n; ++i) {
    const RegionInfo& ri = r.regions[i];
    if (ri.voice) {
      auto [it, fresh] = voiceRepr.emplace(ri.stage, static_cast<uint32_t>(nodeCost.size()));
      if (fresh) {
        nodeCost.push_back(0.0);
        nodeStage.push_back(ri.stage);
      }
      repr[i] = it->second;
    } else if (unitOf[i] != i && unitOf[i] < i && !r.regions[unitOf[i]].voice) {
      repr[i] = repr[unitOf[i]];
    } else {
      repr[i] = static_cast<uint32_t>(nodeCost.size());
      nodeCost.push_back(0.0);
      nodeStage.push_back(-1);
    }
    nodeCost[repr[i]] += rc[i] * scale;
  }
  // Pass 2: graph nodes (a voice node: G tasks + a join; its "entry" is a fork join point).
  const size_t m = nodeCost.size();
  std::vector<uint32_t> entry(m), exitN(m);
  for (size_t k = 0; k < m; ++k) {
    if (nodeStage[k] >= 0 && G > 1) {
      const uint32_t fork = gr.add(0.0, false), join = gr.add(0.0, false);
      for (uint32_t q = 0; q < G; ++q) {
        const uint32_t t = gr.add(nodeCost[k] / G);
        gr.edge(fork, t);
        gr.edge(t, join);
      }
      entry[k] = fork;
      exitN[k] = join;
    } else {
      entry[k] = exitN[k] = gr.add(nodeCost[k]);
    }
  }
  std::vector<std::vector<uint32_t>> preds(m);
  for (size_t i = 0; i < n; ++i)
    for (uint32_t d : r.regions[i].deps)
      if (repr[d] != repr[i]) preds[repr[i]].push_back(repr[d]);
  for (size_t k = 0; k < m; ++k) {
    std::sort(preds[k].begin(), preds[k].end());
    preds[k].erase(std::unique(preds[k].begin(), preds[k].end()), preds[k].end());
    gr.edge(head, entry[k]);
    for (uint32_t p : preds[k]) gr.edge(exitN[p], entry[k]);
    gr.edge(exitN[k], end);
  }
}

struct ProjectResult {
  std::string name;
  uint32_t units = 0, edges = 0;
  double totalNs = 0.0, residualNs = 0.0, biggestShare = 0.0;
  double speedup[3][4] = {};  // [split][P index]: 1, 2, 4, 7
  double speedup2[3][4] = {};  // the same with --sync2-ns
  double critical[3] = {};
};
std::vector<ProjectResult> gResults;

void measureProject(const std::string& name, Rig& rig, const Options& o) {
  {
    std::lock_guard lock(gRecsMutex);
    // Images from earlier projects never run again (their rigs are gone): forget them.
    std::erase_if(gRecs, [](const std::shared_ptr<Rec>& r) { return r.use_count() == 1; });
  }
  for (int i = 0; i < static_cast<int>(48000 / rig.block); ++i) rig.process();  // 1 s: attacks, smoothers
  // Capture the buses (one block, untimed).
  gCapture = true;
  ++gBlock;
  gOrder = 0;
  rig.process();
  gCapture = false;
  // Unit costs: the round with the smallest total; per unit its cost in that round.
  bench::SystemLoad load;
  double best = 1e300;
  std::vector<std::pair<std::shared_ptr<Rec>, std::array<double, 4>>> bestRecs;
  std::vector<double> blockNs;
  for (int round = 0; round < o.rounds; ++round) {
    resetRecs();
    uint64_t total = 0;
    std::vector<double> ns;
    ns.reserve(o.blocks);
    for (int i = 0; i < o.blocks; ++i) {
      ++gBlock;
      gOrder = 0;
      const uint64_t t0 = __rdtsc();
      rig.process();
      const uint64_t dt = __rdtsc() - t0;
      total += dt;
      ns.push_back(static_cast<double>(dt) * nsPerTick());
    }
    const double mean = static_cast<double>(total) * nsPerTick() / o.blocks;
    if (mean < best) {
      best = mean;
      blockNs = std::move(ns);
      bestRecs.clear();
      for (auto& r : liveRecs())
        bestRecs.push_back({r, {static_cast<double>(r->cycles) * nsPerTick() / o.blocks, static_cast<double>(r->calls) / o.blocks,
                                r->calls ? static_cast<double>(r->groups) / r->calls : 0.0,
                                r->groups ? static_cast<double>(r->lanes) / r->groups : 0.0}});
    }
  }
  const double busy = load.busyPercent();
  for (auto& [r, v] : bestRecs) {
    r->nsPerBlock = v[0];
    r->duty = v[1];
    r->avgGroups = v[2];
    r->avgLanes = v[3];
  }
  // Region costs (meters on), then off again.
  std::vector<std::shared_ptr<Rec>> recs;
  for (auto& [r, v] : bestRecs) recs.push_back(r);
  for (auto& r : recs) {
    r->meter->setEnabled(true);
    r->haveReading = false;
  }
  for (int i = 0; i < 4; ++i) rig.process();
  for (auto& r : recs) (void)r->meter->read(r->reading);  // baseline
  for (int i = 0; i < o.blocks; ++i) rig.process();
  for (auto& r : recs) {
    r->haveReading = r->meter->read(r->reading);
    r->meter->setEnabled(false);
  }
  // Edges from the captured pointers.
  std::unordered_map<const float*, uint32_t> producer;
  for (uint32_t k = 0; k < recs.size(); ++k)
    for (const float* p : recs[k]->outs)
      if (p != nullptr) producer[p] = k;
  std::vector<std::vector<uint32_t>> preds(recs.size());
  uint32_t edges = 0, matched = 0, unmatched = 0;
  for (uint32_t k = 0; k < recs.size(); ++k) {
    for (const float* p : recs[k]->ins) {
      if (p == nullptr) continue;
      const auto it = producer.find(p);
      if (it == producer.end() || it->second == k) {
        ++unmatched;
        continue;
      }
      ++matched;
      preds[k].push_back(it->second);
    }
    std::sort(preds[k].begin(), preds[k].end());
    preds[k].erase(std::unique(preds[k].begin(), preds[k].end()), preds[k].end());
    edges += static_cast<uint32_t>(preds[k].size());
  }
  double sumUnits = 0.0, biggest = 0.0;
  uint32_t big = 0;
  for (uint32_t k = 0; k < recs.size(); ++k) {
    sumUnits += recs[k]->nsPerBlock;
    if (recs[k]->nsPerBlock > biggest) {
      biggest = recs[k]->nsPerBlock;
      big = k;
    }
  }
  const double residual = std::max(0.0, best - sumUnits);
  const bench::Stats bs = bench::summarize(blockNs);
  std::printf("\n== %s (block %u, %d x %d blocks, system load %.0f %%) ==\n", name.c_str(), rig.block, o.rounds, o.blocks, busy);
  std::printf("  block: mean %.0f ns, median %.0f, p99 %.0f, max %.0f  (%.2f %% of a core)\n", best, bs.medianNs, bs.p99Ns, bs.maxNs,
              100.0 * best / (rig.block / kRate * 1e9));
  std::printf("  units that ran: %zu; images %.0f ns (%.1f %%), residual (engine, timeline, hook, meters, runUnit, voice host) %.0f ns\n",
              recs.size(), sumUnits, best > 0 ? 100.0 * sumUnits / best : 0.0, residual);
  std::printf("  edges %u (input pointers matched %u, from no unit %u: device / clip / silence / PDC lines)\n", edges, matched, unmatched);
  std::printf("  %-4s %7s %5s %10s %6s %5s %6s %6s %7s %s\n", "#", "ops", "voice", "ns/block", "share", "duty", "groups", "lanes", "regions", "preds");
  for (uint32_t k = 0; k < recs.size(); ++k) {
    const Rec& r = *recs[k];
    if (recs.size() > 40 && r.nsPerBlock < 0.01 * best && k != big) continue;
    std::string ps;
    for (uint32_t p : preds[k]) ps += std::to_string(p) + " ";
    if (ps.size() > 60) ps = ps.substr(0, 57) + "...";
    std::printf("  %-4u %7u %5s %10.0f %5.1f%% %5.2f %6.2f %6.2f %7zu %s\n", k, r.ops, r.hasVoice ? "yes" : "", r.nsPerBlock,
                100.0 * r.nsPerBlock / best, r.duty, r.avgGroups, r.avgLanes, r.regions.size(), ps.c_str());
  }
  if (recs.size() > 40) std::printf("  (units under 1 %% of the block not listed)\n");
  ProjectResult pr;
  pr.name = name + (rig.block != 64 ? " @" + std::to_string(rig.block) : "");
  pr.units = static_cast<uint32_t>(recs.size());
  pr.edges = edges;
  pr.totalNs = best;
  pr.residualNs = residual;
  pr.biggestShare = best > 0 ? biggest / best : 0.0;
  // The task graphs.
  const uint32_t Ps[4] = {1, 2, 4, 7};
  const char* splitName[3] = {"(a) units", "(b) +voice groups", "(c) +regions"};
  std::printf("  ideal speedup (task %.0f ns, sync %.0f ns per parallel block; residual serial):\n", o.taskNs, o.syncNs);
  for (int sp = 0; sp < 3; ++sp) {
    Graph gr;
    const uint32_t root = gr.add(residual);
    std::vector<uint32_t> st(recs.size()), en(recs.size());
    for (uint32_t k = 0; k < recs.size(); ++k) {
      st[k] = gr.add(0.0, false);
      en[k] = gr.add(0.0, false);
    }
    for (uint32_t k = 0; k < recs.size(); ++k) {
      gr.edge(root, st[k]);
      for (uint32_t p : preds[k]) gr.edge(en[p], st[k]);
      addUnit(gr, *recs[k], static_cast<Split>(sp), rig.block, st[k], en[k]);
    }
    for (int pi = 0; pi < 4; ++pi) {
      const Sched s = listSchedule(gr, Ps[pi], o.taskNs);
      const double ms = s.makespan + (Ps[pi] > 1 ? o.syncNs : 0.0);
      pr.speedup[sp][pi] = ms > 0 ? best / ms : 1.0;  // < 1: below the threshold, the block stays serial
      const double ms2 = s.makespan + (Ps[pi] > 1 ? o.sync2Ns : 0.0);
      pr.speedup2[sp][pi] = ms2 > 0 ? best / ms2 : 1.0;
      if (pi == 0) pr.critical[sp] = listSchedule(gr, 2, o.taskNs).critical;
    }
    std::printf("\r    %-18s tasks %5zu  critical path %8.0f ns (max speedup %5.2f)  P=2 %5.2f  P=4 %5.2f  P=7 %5.2f\n", splitName[sp],
                gr.tasks(), pr.critical[sp], best / std::max(1.0, pr.critical[sp] + o.syncNs), pr.speedup[sp][1], pr.speedup[sp][2],
                pr.speedup[sp][3]);
  }
  // The biggest unit's region graph.
  if (!recs.empty()) {
    const Rec& r = *recs[big];
    uint32_t loops = 0, voiceRegions = 0, control = 0, stages = 0;
    for (const RegionInfo& ri : r.regions) {
      loops += ri.kind == g::RegionKind::Loop ? 1 : 0;
      control += ri.kind == g::RegionKind::Control ? 1 : 0;
      voiceRegions += ri.voice ? 1 : 0;
      stages = std::max(stages, ri.stage + 1);
    }
    std::printf("  biggest unit #%u: %u ops, %zu regions (%u loop, %u control, %u voice) in %u stages; metered: %s",
                big, r.ops, r.regions.size(), loops, control, voiceRegions, stages, r.haveReading ? "yes" : "NO");
    if (r.haveReading) {
      double sum = 0.0;
      uint32_t timingUnits = 0;
      for (size_t i = 0; i < r.reading.regionNsPerFrame.size(); ++i) {
        sum += r.reading.regionNsPerFrame[i] * rig.block;
        if (i < r.reading.units.size() && r.reading.units[i] == i) ++timingUnits;
      }
      std::printf(" (%u timing units; regions %.0f of %.0f ns metered)\n", timingUnits, sum, r.reading.totalNsPerFrame * rig.block);
      Graph gr;
      const uint32_t s0 = gr.add(0.0, false), e0 = gr.add(0.0, false);
      addUnit(gr, r, Split::Regions, rig.block, s0, e0);
      std::printf("    alone, as regions: critical path %.0f of %.0f ns; P=2 %.2f P=4 %.2f P=7 %.2f\n", listSchedule(gr, 2, o.taskNs).critical,
                  r.nsPerBlock, r.nsPerBlock / (listSchedule(gr, 2, o.taskNs).makespan + o.syncNs),
                  r.nsPerBlock / (listSchedule(gr, 4, o.taskNs).makespan + o.syncNs), r.nsPerBlock / (listSchedule(gr, 7, o.taskNs).makespan + o.syncNs));
      if (o.regions) {
        std::vector<uint32_t> idx(r.regions.size());
        std::iota(idx.begin(), idx.end(), 0u);
        std::sort(idx.begin(), idx.end(), [&](uint32_t a, uint32_t b) { return r.reading.regionNsPerFrame[a] > r.reading.regionNsPerFrame[b]; });
        for (size_t q = 0; q < std::min<size_t>(15, idx.size()); ++q) {
          const uint32_t i = idx[q];
          const RegionInfo& ri = r.regions[i];
          std::printf("    region %5u stage %2u %-7s %5u ops  %8.0f ns  deps %zu\n", i, ri.stage,
                      ri.kind == g::RegionKind::Loop ? "loop" : ri.kind == g::RegionKind::Control ? "control" : "block", ri.ops,
                      r.reading.regionNsPerFrame[i] * rig.block, ri.deps.size());
        }
      }
    } else {
      std::printf("\n");
    }
  }
  gResults.push_back(pr);
}

}  // namespace

int main(int argc, char** argv) {
  Options o;
  std::string only, userDir;
  bool pin = true;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : ""; };
    if (a == "--only") only = next();
    else if (a == "--block") o.block = static_cast<uint32_t>(std::max(1, std::atoi(next())));
    else if (a == "--rounds") o.rounds = std::max(1, std::atoi(next()));
    else if (a == "--blocks") o.blocks = std::max(10, std::atoi(next()));
    else if (a == "--user") userDir = next();
    else if (a == "--task-ns") o.taskNs = std::atof(next());
    else if (a == "--sync-ns") o.syncNs = std::atof(next());
    else if (a == "--sync2-ns") o.sync2Ns = std::atof(next());
    else if (a == "--no-pin") pin = false;
    else if (a == "--regions") o.regions = true;
  }
  auto want = [&](const char* n) {
    if (only.empty()) return true;
    size_t p = 0;
    while (p <= only.size()) {
      const size_t q = std::min(only.find(',', p), only.size());
      if (only.substr(p, q - p) == n) return true;
      p = q + 1;
    }
    return false;
  };
  if (pin) {
    bench::pinCurrentThread(bench::cpuTopology().coreMask(2));
    bench::raisePriority();
  }
  std::printf("MT.0 units: %s, %s build, block %u frames at 48 kHz\n", bench::cpuBrand().c_str(), bench::presetName(), o.block);
  DenormalGuard dg;
  if (want("fixture")) {
    FixtureRig rig(o.block);
    measureProject("fixture (30 FM tracks x 28 fx)", rig, o);
  }
  auto doc = [&](const char* key, const std::string& name, const std::function<void(Proj&)>& build, bool idle = true) {
    if (!want(key)) return;
    Proj p;
    build(p);
    LinkRig rig(p.store.current(), o.block, idle);
    measureProject(name, rig, o);
  };
  doc("64x8", "64x8 notes (64 default-instrument tracks, 8 returns)", [](Proj& p) { mixer(p, 64, 8); });
  doc("op16", "operator 16 voices (1 track)", [](Proj& p) { (void)p.midi("module:operator", 16); });
  doc("op16x4", "operator 16 tracks x 4 voices", [](Proj& p) {
    for (int t = 0; t < 16; ++t) (void)p.midi("module:operator", 4);
  });
  doc("reverb16", "reverb Hall 16 lanes (default 3 notes + utility)", [](Proj& p) {
    const TrackId id = p.midi("", 3);
    (void)p.fx(id, "module:utility");
    const DeviceId gdev = p.fx(id, "module:reverb");
    ops::ReverbChange c;
    c.preset = ReverbPreset::Hall;
    c.lanes = 16;
    (void)p.run(ops::setReverb(*p.store.current(), p.ids, gdev, c));
  });
  if (!userDir.empty()) {
    auto load = [&](Proj& p, bool note) {
      if (!openProject(userDir, p.store).ok()) {
        std::fprintf(stderr, "cannot open %s\n", userDir.c_str());
        std::exit(20);
      }
      if (!note) return;
      TrackId first{};
      forEachTrack(*p.store.current(), [&](const Track& t, const Track*) {
        if (!first.valid() && t.kind == TrackKind::Midi) first = t.id;
      });
      if (first.valid()) p.notes(first, 1);
    };
    doc("user", "user project as saved", [&](Proj& p) { load(p, false); });
    doc("user+note", "user project + one held note", [&](Proj& p) { load(p, true); });
    doc("user-busy", "user project + one held note, idle units off", [&](Proj& p) { load(p, true); }, false);
  }
  if (want("voices")) {
    std::printf("\n== voices: one Operator track, N held notes (block %u) ==\n", o.block);
    for (uint32_t v : {1u, 2u, 4u, 8u, 9u, 16u}) {
      Proj p;
      (void)p.midi("module:operator", v);
      LinkRig rig(p.store.current(), o.block, true);
      {
        std::lock_guard lock(gRecsMutex);
        std::erase_if(gRecs, [](const std::shared_ptr<Rec>& r) { return r.use_count() == 1; });
      }
      for (int i = 0; i < static_cast<int>(48000 / rig.block); ++i) rig.process();
      double best = 1e300, bestUnit = 0.0, groups = 0.0, lanes = 0.0;
      for (int round = 0; round < o.rounds; ++round) {
        resetRecs();
        uint64_t total = 0;
        for (int i = 0; i < o.blocks; ++i) {
          ++gBlock;
          gOrder = 0;
          const uint64_t t0 = __rdtsc();
          rig.process();
          total += __rdtsc() - t0;
        }
        const double mean = static_cast<double>(total) * nsPerTick() / o.blocks;
        if (mean < best) {
          best = mean;
          bestUnit = 0.0;
          for (auto& r : liveRecs())
            if (r->hasVoice) {
              bestUnit = static_cast<double>(r->cycles) * nsPerTick() / o.blocks;
              groups = r->calls ? static_cast<double>(r->groups) / r->calls : 0.0;
              lanes = r->groups ? static_cast<double>(r->lanes) / r->groups : 0.0;
            }
        }
      }
      std::printf("  %2u voices: block %7.0f ns, Operator image %7.0f ns, occupied groups %.2f (%.2f lanes each), %.0f ns per voice\n", v,
                  best, bestUnit, groups, lanes, bestUnit / v);
    }
  }
  if (!gResults.empty()) {
    std::printf("\n== summary (block %u; task %.0f ns, sync %.0f ns) ==\n", o.block, o.taskNs, o.syncNs);
    std::printf("  %-52s %5s %9s %6s | %-17s | %-17s | %-17s\n", "project", "units", "ns/block", "big", "(a) P=2/4/7", "(b) P=2/4/7", "(c) P=2/4/7");
    for (const ProjectResult& r : gResults)
      std::printf("  %-52s %5u %9.0f %5.1f%% | %4.2f %4.2f %4.2f    | %4.2f %4.2f %4.2f    | %4.2f %4.2f %4.2f\n", r.name.c_str(), r.units,
                  r.totalNs, 100.0 * r.biggestShare, r.speedup[0][1], r.speedup[0][2], r.speedup[0][3], r.speedup[1][1], r.speedup[1][2],
                  r.speedup[1][3], r.speedup[2][1], r.speedup[2][2], r.speedup[2][3]);
    if (o.sync2Ns >= 0.0) {
      std::printf("\n== summary (block %u; task %.0f ns, sync %.0f ns) ==\n", o.block, o.taskNs, o.sync2Ns);
      for (const ProjectResult& r : gResults)
        std::printf("  %-52s %5u %9.0f %5.1f%% | %4.2f %4.2f %4.2f    | %4.2f %4.2f %4.2f    | %4.2f %4.2f %4.2f\n", r.name.c_str(), r.units,
                    r.totalNs, 100.0 * r.biggestShare, r.speedup2[0][1], r.speedup2[0][2], r.speedup2[0][3], r.speedup2[1][1],
                    r.speedup2[1][2], r.speedup2[1][3], r.speedup2[2][1], r.speedup2[2][2], r.speedup2[2][3]);
    }
  }
  return 0;
}
