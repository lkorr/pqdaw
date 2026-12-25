// Per-unit compile driver (T1.x-arch1): pq/engine/project_compile.h describes it.
#include "pq/engine/project_compile.h"

#include <algorithm>
#include <optional>
#include <bit>
#include <chrono>
#include <cmath>
#include <string_view>
#include <unordered_map>
#include <utility>

#include "pq/dsp/atoms.h"
#include "pq/graph/infer.h"
#include "pq/graph/latency.h"
#include "pq/graph/optimise.h"
#include "pq/graph/patch_file.h"

namespace pq::engine {

namespace {

Error compileError(ErrorCode code, const std::string& m) { return Error{code, "project compile: " + m, {}}; }

double msSince(std::chrono::steady_clock::time_point t0) {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

const graph::Patch& scheduledPatch(const CompiledUnit& cu) {
  return cu.schedule->rewritten ? cu.schedule->rewritten->patch : cu.typed->patch;
}

bool sameUnits(const graph::ProjectPartition& a, const graph::ProjectPartition& b) {
  if (a.units.size() != b.units.size() || a.buses.size() != b.buses.size()) return false;
  // TMM.17: and the same instrument member. A MIDI track whose first device starts or stops being an instrument changes
  // role (Instrument <-> Audio) without changing its unit's tracks: the unit must become a voice unit or stop being one
  // (a new VoiceEngine: rebuild), never be recompiled against the old voice context.
  for (size_t u = 0; u < a.units.size(); ++u)
    if (a.units[u].tracks != b.units[u].tracks || a.units[u].voiceTrack != b.units[u].voiceTrack) return false;
  for (size_t k = 0; k < a.buses.size(); ++k)
    if (!(a.buses[k].source == b.buses[k].source) || a.buses[k].producer != b.buses[k].producer ||
        a.buses[k].readers != b.buses[k].readers)
      return false;
  return a.outputBus == b.outputBus;
}

uint32_t voiceGroupsOf(const CompiledUnit& cu) { return cu.voices ? voiceGroupsFor(cu.maxVoices) : 1u; }

// T4.12-fix1: the polyphony of unit u — its instrument track's own (ProjectTrack::maxVoices), else the default.
uint32_t polyphonyOf(const ProjectCompileOptions& o, const graph::ProjectGraph& g, const graph::ProjectUnit& pu) {
  if (pu.voiceTrack == graph::kNone) return 0;
  const uint32_t own = pu.voiceTrack < g.tracks.size() ? g.tracks[pu.voiceTrack].maxVoices : 0u;
  return std::max(own > 0 ? own : o.voice.maxVoices, 1u);
}

// IG.1-2: the voice stealing of unit u — its instrument track's (ProjectTrack::steal: an instrument group's), or −1.
int32_t stealOf(const graph::ProjectGraph& g, const graph::ProjectUnit& pu) {
  if (pu.voiceTrack == graph::kNone || pu.voiceTrack >= g.tracks.size()) return -1;
  return g.tracks[pu.voiceTrack].steal;
}

// DR.1: the choke groups of unit u — its instrument track's (ProjectTrack::choke), or none.
std::array<uint8_t, 128> chokeOf(const graph::ProjectGraph& g, const graph::ProjectUnit& pu) {
  if (pu.voiceTrack == graph::kNone || pu.voiceTrack >= g.tracks.size() || !g.tracks[pu.voiceTrack].choke) return {};
  return *g.tracks[pu.voiceTrack].choke;
}

// The VoiceEngine configuration of a compiled unit.
VoiceConfig voiceConfigOf(const ProjectCompileOptions& o, const CompiledUnit& cu) {
  VoiceConfig vc = o.voice;
  if (cu.voices) vc.maxVoices = cu.maxVoices;
  if (cu.voices) vc.choke = cu.choke;
  if (cu.voices && cu.steal >= 0)
    vc.steal = cu.steal == 1 ? StealPolicy::Quietest : cu.steal == 2 ? StealPolicy::None : StealPolicy::Oldest;
  return vc;
}

}  // namespace

uint32_t globalRampFrames(const graph::Schedule& s) {
  uint32_t frames = 0;
  for (const graph::Ramp& r : s.ramps) {
    const graph::Op& op = s.ops[r.op];
    if (op.lanes != 1) continue;  // voice ramps: no voice sounds in an idle unit (lane resets start them afresh)
    const graph::Operand& f = s.operands[op.firstOperand + 1];
    if (f.kind == graph::Operand::Kind::Const && f.index < s.constants.size())
      frames = std::max(frames, static_cast<uint32_t>(std::max(0.0f, s.constants[f.index].value)));
  }
  return frames;
}

uint32_t idleAfterBlocks(const graph::TypedPatch& typed, uint32_t maxBlockFrames, uint32_t rampFrames) {
  using namespace graph;
  const Patch& p = typed.patch;
  const Adjacency adj = p.adjacency();
  const AtomId gain = atomId("gain"), gainAdd = atomId("gain_add"), voiceSum = atomId("voice_sum");
  const AtomId mul = atomId("mul");
  const AtomId clipPlayer = atomId("clipPlayer");  // T5.4: an engine source; silent in a block without clip audio
  auto global = [&](NodeIndex n) {
    for (uint32_t o = 0; o < p.node(n).numOutputs; ++o)
      if (typed.outputType(n, o).poly == Poly::Voice) return false;
    return true;
  };
  // Settling: every global stateful node is a gain with a constant time (in samples after optimise()).
  double maxTime = 0.0;
  for (NodeIndex n = 0; n < p.nodeCount(); ++n) {
    const Node& nd = p.node(n);
    if (nd.kind != NodeKind::Atom || !global(n) || !atomSignature(nd.atom).has(atom_flags::kStateful)) continue;
    if (nd.atom == clipPlayer) continue;  // its state is the engine's (the timeline's clip player)
    if (nd.atom != gain && nd.atom != gainAdd) return 0;
    const uint32_t timeIn = nd.atom == gain ? 2u : 3u;
    const WireIndex w = adj.driver[p.flatInput(n, timeIn)];
    double t = 0.002 * 768000.0;  // unconnected (optimise() wires the default): 2 ms at the highest rate
    if (w != kNone) {
      const NodeIndex d = p.wire(w).from.node;
      if (p.node(d).kind != NodeKind::Const) return 0;
      t = p.constant(d).value();
      if (!typed.durationsInSamples) return 0;
    }
    if (!(t >= 0.0) || t > 1e7) return 0;
    maxTime = std::max(maxTime, t);
  }
  // Zero propagation (memoised; -1 unknown, 0 not zero, 1 zero). Cycles count as not zero. M4 review M9: evaluated on
  // an explicit stack (a deep rack nest is a long chain of mixers), in the recursive version's order, short-circuits
  // included (so a cycle reads "in progress" exactly where it did).
  std::vector<int8_t> zero(p.nodeCount(), -1);
  enum class Op : uint8_t { And, Or };
  struct Eval {
    NodeIndex n;
    Op op = Op::And;
    uint32_t inputs[8] = {};  // the inputs to read, in order (at most 8 here; others use `first`/`count`)
    uint32_t count = 0;       // inputs to read
    bool list = false;        // inputs[] holds them; else 0 … count − 1
    uint32_t pos = 0;
    bool acc = true;
  };
  std::vector<Eval> stack;
  // Starts evaluating `n`: false when its value is known at once (into *out).
  auto enter = [&](NodeIndex n, bool& out) -> bool {
    if (zero[n] >= 0) {
      out = zero[n] == 1;
      return false;
    }
    zero[n] = 0;  // in progress: a cycle is not zero
    const Node& nd = p.node(n);
    Eval e{n};
    bool leaf = true, z = false;
    switch (nd.kind) {
      case NodeKind::Input: z = true; break;  // a root input: its bus is silent
      case NodeKind::Const: z = p.constant(n).value() == 0.0; break;
      case NodeKind::Atom: {
        const std::string_view name = atomSignature(nd.atom).name;
        if (nd.atom == voiceSum || nd.atom == clipPlayer) {
          z = true;  // no voice sounds; no clip of its slot has audio (ProjectConfig::clipActive)
        } else if (nd.atom == mul) {
          leaf = false, e.op = Op::Or, e.acc = false, e.count = 2;
        } else if (nd.atom == gain) {
          leaf = false, e.count = 1;
        } else if (nd.atom == gainAdd) {
          leaf = false, e.count = 2;
        } else if (name == "select") {
          leaf = false, e.list = true, e.inputs[0] = 1, e.inputs[1] = 2, e.count = 2;
        } else if (name == "add" || name == "sub" || name == "neg" || name == "abs" || name == "pack" ||
                   name == "channel" || name == "min" || name == "max") {
          leaf = false, e.count = name == "channel" ? 1u : nd.numInputs;
        }
        break;
      }
      default: break;
    }
    if (leaf || e.count == 0) {
      out = leaf ? z : e.acc;
      zero[n] = out ? 1 : 0;
      return false;
    }
    stack.push_back(e);
    return true;
  };
  // inputZero of input `i` of `n` (an unconnected input reads a default: not 0 in general).
  auto isInputZero = [&](NodeIndex n0, uint32_t i0) -> bool {
    const WireIndex w0 = adj.driver[p.flatInput(n0, i0)];
    if (w0 == kNone) return false;
    bool result = false;
    if (!enter(p.wire(w0).from.node, result)) return result;
    while (!stack.empty()) {
      Eval& e = stack.back();
      const bool done = e.pos == e.count || (e.op == Op::And ? !e.acc : e.acc);
      if (done) {
        result = e.acc;
        zero[e.n] = result ? 1 : 0;
        stack.pop_back();
        if (!stack.empty()) {
          Eval& parent = stack.back();
          parent.acc = parent.op == Op::And ? parent.acc && result : parent.acc || result;
        }
        continue;
      }
      const uint32_t i = e.list ? e.inputs[e.pos] : e.pos;
      ++e.pos;
      const WireIndex w = adj.driver[p.flatInput(e.n, i)];
      bool r = false;
      if (w != kNone && enter(p.wire(w).from.node, r)) continue;  // `e` may move: re-read next turn
      Eval& top = stack.back();
      top.acc = top.op == Op::And ? top.acc && r : top.acc || r;
    }
    return result;
  };
  for (NodeIndex n = 0; n < p.nodeCount(); ++n) {
    const NodeKind k = p.node(n).kind;
    if (k != NodeKind::Output && k != NodeKind::Export) continue;
    if (typed.inputType(n, 0).poly == Poly::Voice) continue;  // voice outputs: not produced without voices
    if (!isInputZero(n, 0)) return 0;
  }
  // |residual| ≤ a few units decays below the 3e-8 snap threshold within 20 time constants (e^-20 ≈ 2e-9).
  const double frames = std::max(std::ceil(20.0 * std::max(maxTime, 1.0)), static_cast<double>(rampFrames));
  return static_cast<uint32_t>(std::min(1e6, std::ceil(frames / std::max(maxBlockFrames, 1u)))) + 1;
}

ProjectCompiler::ProjectCompiler(ProjectCompileOptions options) : opt_(std::move(options)) {}

Result<CompiledUnit> ProjectCompiler::compileUnit(const graph::ProjectGraph& g, uint32_t u,
                                                  const graph::StateLayout* previous) {
  using namespace graph;
  const auto t0 = std::chrono::steady_clock::now();
  const std::string who = "unit '" + partition_.units[u].name + "': ";
  double composeMs = 0.0, inferMs = 0.0, optimiseMs = 0.0;  // FD.8: the front end by stage (CompiledUnit)
  // compose → infer → optimise; `probes` (optional) locates values in the result (T6.2: the internal wires' sources).
  // The unit patch stays at one address while its typed patch is used (TypedPatch::instances point into it).
  // MX.5: the graph composed (the project's, or a copy whose member patches carry aligned cables' delays).
  const ProjectGraph* gp = &g;
  auto front = [&](std::span<const double> wireDelay, std::span<const ProbeTarget> probes,
                   std::vector<ProbePoint>* points) -> Result<std::pair<std::unique_ptr<UnitPatch>, TypedPatch>> {
    auto ts = std::chrono::steady_clock::now();
    auto lap = [&](double& into) {
      into += msSince(ts);
      ts = std::chrono::steady_clock::now();
    };
    auto composed = composeUnit(*gp, partition_, u, busTypes_, wireDelay);
    if (!composed.ok()) return composed.error();
    auto up = std::make_unique<UnitPatch>(std::move(composed.value()));
    lap(composeMs);
    InferOptions io;
    io.library = &up->library;
    io.voiceContext = up->voices;
    io.probes = probes;
    io.blameDepth = 2;  // WI.1: unit root → track call (NodeId = track id) → track-patch node; work only on errors
    auto infd = inferDetailed(up->patch, io);
    lap(inferMs);
    if (!infd.ok()) {
      for (size_t i = 0; i < infd.blames.size() && i < infd.diagnostics.size(); ++i)
        for (const TypeBlame& tb : infd.blames[i]) {
          if (tb.consumer.size() != 2) continue;  // not inside a track patch (a unit-root node)
          UnitTypeFailure f;
          for (uint32_t t : partition_.units[u].tracks)
            if (g.tracks[t].id == tb.consumer[0].value) f.track = t;
          if (f.track == graph::kNone) continue;  // a helper call of the unit root, not a track
          f.consumer = tb.consumer[1].value;
          f.source = tb.source.size() == 2 && tb.source[0] == tb.consumer[0] ? tb.source[1].value : 0u;
          f.message = infd.diagnostics[i].message;
          typeFailures_.push_back(std::move(f));
        }
      io.blameDepth = 0;
      auto again = infer(up->patch, io);  // the formatted message
      return compileError(again.ok() ? ErrorCode::Type : again.error().code, who + (again.ok() ? std::string("infer") : again.error().message));
    }
    OptimiseOptions oo;
    oo.sampleRate = opt_.sampleRate;
    std::vector<uint32_t> valueMap;
    if (points != nullptr) oo.valueMap = &valueMap;
    std::vector<NodeId> shadows;  // AQ.8: they write no displays (ProjectTrack::shadow)
    for (const uint32_t t : partition_.units[u].tracks)
      if (gp->tracks[t].shadow) shadows.push_back(NodeId{gp->tracks[t].id});
    oo.untapped = shadows;
    auto opt = optimise(std::move(infd.typed), oo);
    if (!opt.ok()) return compileError(opt.error().code, who + opt.error().message);
    if (points != nullptr) *points = probePoints(opt.value().patch, infd.probeSources, valueMap);
    lap(optimiseMs);
    return std::pair<std::unique_ptr<UnitPatch>, TypedPatch>(std::move(up), std::move(opt.value()));
  };
  // MX.5 (pq/graph/project.h "ALIGNED CABLES"; doc lower.h "Aligned cables"): the cables meeting at one block of a
  // member's patch arrive aligned. A first front end probes each cable's arrival (graph::pathLatency at its value); a
  // set whose arrivals differ gets its early delayable cables' `latency` frames set to the difference in a copy of the
  // member's patch, and the unit is composed from the copies. Only a unit with an aligned set pays the probes, only a
  // misaligned one the extra front end.
  ProjectGraph aligned;                    // the copy (gp points at it once used)
  std::vector<std::unique_ptr<Patch>> alignedPatches;  // its member patches (outlive the front ends below)
  std::optional<Result<std::pair<std::unique_ptr<UnitPatch>, TypedPatch>>> reuse;  // the probe pass, when aligned already
  {
    std::vector<ProbeTarget> ap;
    std::vector<std::pair<uint32_t, const AlignSet*>> setOf;  // per member with sets: (track, set) in probe order
    for (uint32_t t : partition_.units[u].tracks) {
      if (!g.tracks[t].align) continue;
      for (const AlignSet& set : *g.tracks[t].align)
        for (const AlignCable& c : set.cables) {
          ProbeTarget pt;
          pt.path = {NodeId{g.tracks[t].id}};
          pt.node = c.at;
          pt.output = c.output;
          ap.push_back(std::move(pt));
          setOf.emplace_back(t, &set);
        }
    }
    if (!ap.empty()) {
      std::vector<ProbePoint> pts;
      auto fa = front({}, ap, &pts);
      if (!fa.ok()) return fa.error();
      const std::vector<double> lat = pathLatency(fa.value().second);
      std::vector<std::vector<std::pair<NodeId, double>>> delays(g.tracks.size());  // per track: (const, frames)
      for (size_t k = 0; k < ap.size();) {
        const AlignSet& set = *setOf[k].second;
        const uint32_t t = setOf[k].first;
        double latest = 0.0;
        std::vector<double> arrive(set.cables.size(), 0.0);
        for (size_t c = 0; c < set.cables.size(); ++c) {
          const ProbePoint& pp = pts[k + c];
          arrive[c] = pp.node != kNone && pp.node < lat.size() ? lat[pp.node] : 0.0;  // optimised away: a constant
          latest = std::max(latest, arrive[c]);
        }
        for (size_t c = 0; c < set.cables.size(); ++c)
          if (const double d = std::round(latest - arrive[c]); d >= 1.0 && set.cables[c].delay.valid())
            delays[t].emplace_back(set.cables[c].delay, d);
        k += set.cables.size();
      }
      if (std::any_of(delays.begin(), delays.end(), [](const auto& v) { return !v.empty(); })) {
        aligned = g;
        for (uint32_t t = 0; t < delays.size(); ++t) {
          if (delays[t].empty()) continue;
          auto copy = std::make_unique<Patch>(*g.tracks[t].patch);
          for (NodeIndex n = 0; n < copy->nodeCount(); ++n)
            for (const auto& [id, frames] : delays[t])
              if (copy->node(n).id == id && copy->node(n).kind == NodeKind::Const) copy->constant(n) = Constant::real(frames);
          aligned.tracks[t].patch = copy.get();
          alignedPatches.push_back(std::move(copy));
        }
        gp = &aligned;
      } else {
        reuse.emplace(std::move(fa));
      }
    }
  }
  // T6.2 (PDC inside a merged unit): the audio wires into each member track arrive aligned. Each Audio / Sidechain
  // wire's source has a latency (a member's port: the unit's path latency to it; a bus: 0, the program aligns the
  // buses the unit reads); the wires into one track are delayed to the latest of them (wireDelay). Modulation wires
  // are not (SPEC §15 2026-10-24). Only a unit with an internal source pays the probes, and only a misaligned one a
  // second front end.
  std::vector<uint32_t> intoUnit, internalSrc;  // wire indices: Audio / Sidechain into u; those from a member of u
  for (uint32_t wi = 0; wi < g.wires.size(); ++wi) {
    const ProjectWire& w = g.wires[wi];
    if (w.kind == WireKind::Modulation || w.to.track >= partition_.unitOf.size() || partition_.unitOf[w.to.track] != u) continue;
    if (w.apart) continue;  // (aligned above: the track's sources waiting for it too would count it twice)
    intoUnit.push_back(wi);
    if (w.from.track < partition_.unitOf.size() && partition_.unitOf[w.from.track] == u) internalSrc.push_back(wi);
  }
  std::vector<ProbeTarget> probes;
  std::vector<ProbePoint> points;
  for (uint32_t wi : internalSrc) {
    const ProjectPort& from = g.wires[wi].from;
    const SubcircuitRef sig = subcircuitSignature(*g.tracks[from.track].patch);
    ProbeTarget t;
    t.node = NodeId{g.tracks[from.track].id};
    for (uint16_t o = 0; o < sig.outputs.size(); ++o)
      if (sig.outputs[o].name == from.port) t.output = o;
    probes.push_back(std::move(t));
  }
  auto fe = reuse && probes.empty() ? std::move(*reuse) : front({}, probes, probes.empty() ? nullptr : &points);
  if (!fe.ok()) return fe.error();
  std::vector<double> target(g.tracks.size(), 0.0);  // per member track: the latest audio arriving into it (T6.2b: T(t))
  if (!internalSrc.empty()) {
    const std::vector<double> lat = pathLatency(fe.value().second);
    std::vector<double> arrive(g.wires.size(), 0.0);  // per wire: its source's latency (a bus: 0)
    for (size_t k = 0; k < internalSrc.size(); ++k) {
      const ProbePoint& pp = points[k];
      const PortType& t = pp.node != kNone ? fe.value().second.outputType(pp.node, pp.output) : PortType{};
      arrive[internalSrc[k]] = pp.node != kNone && t.kind == Kind::Real ? lat[pp.node] : 0.0;
    }
    for (uint32_t wi : intoUnit) target[g.wires[wi].to.track] = std::max(target[g.wires[wi].to.track], arrive[wi]);
    std::vector<double> wireDelay(g.wires.size(), 0.0);
    bool any = false;
    for (uint32_t wi : intoUnit) {
      const double d = std::round(target[g.wires[wi].to.track] - arrive[wi]);
      // A bool or optimised-away source cannot take a `latency` node: only real values arrive late (or early).
      const auto in = std::find(internalSrc.begin(), internalSrc.end(), wi);
      bool real = in == internalSrc.end() || points[in - internalSrc.begin()].node != kNone;
      if (in == internalSrc.end())
        for (uint32_t b = 0; b < partition_.buses.size(); ++b)
          if (partition_.buses[b].source == g.wires[wi].from) real = busTypes_[b].kind == Kind::Real;
      if (d >= 1.0 && real) {
        wireDelay[wi] = d;
        any = true;
      }
    }
    if (any) {
      fe = front(wireDelay, {}, nullptr);
      if (!fe.ok()) return fe.error();
    }
  }
  const UnitPatch& upv = *fe.value().first;
  Result<TypedPatch> opt(std::move(fe.value().second));
  ScheduleOptions so;
  so.sampleRate = opt_.sampleRate;
  so.visualMode = opt_.visualMode;
  so.previous = previous;
  so.sleep = opt_.sleep;
  so.paramRamps = opt_.paramRamps;
  so.maxLoopSubBlock = opt_.maxLoopSubBlock;
  so.runtimeLoopBounds = opt_.runtimeLoopBounds;
  so.voiceCones = opt_.voiceCones;
  const auto tSchedule = std::chrono::steady_clock::now();
  ScheduleResult sr = scheduleDetailed(opt.value(), so);
  const double scheduleMs = msSince(tSchedule);
  if (!sr.ok()) {
    // BR.A: a refused loop's nodes, as the track-patch NodeIds they come from (unit root → track call → its node).
    const TypedPatch& tp = opt.value();
    for (size_t l = 0; l < sr.refusedLoops.size(); ++l) {
      const std::string& msg = sr.diagnostics[std::min(l, sr.diagnostics.size() - 1)].message;
      for (const NodeIndex m : sr.refusedLoops[l]) {
        if (m >= tp.origin.size()) continue;
        uint32_t inst = tp.origin[m].instance;
        NodeIndex node = tp.origin[m].node;
        if (inst >= tp.instances.size() || node == kNone) continue;
        // Walk up to the instance whose caller is the unit root (the track call): its patch is the track patch.
        while (inst != 0 && tp.instances[inst].parent != 0 && tp.instances[inst].parent != kNone) {
          node = tp.instances[inst].callNode;
          inst = tp.instances[inst].parent;
        }
        if (inst == 0 || tp.instances[inst].patch == nullptr) continue;  // a node of the unit root itself
        const uint32_t callId = tp.instances[0].patch->node(tp.instances[inst].callNode).id.value;
        uint32_t track = graph::kNone;
        for (uint32_t t : partition_.units[u].tracks)
          if (g.tracks[t].id == callId) track = t;
        if (track == graph::kNone) continue;
        const uint32_t id = tp.instances[inst].patch->node(node).id.value;
        auto it = std::find_if(loopFailures_.begin(), loopFailures_.end(), [&](const UnitLoopFailure& f) {
          return f.track == track && f.message == msg;
        });
        if (it == loopFailures_.end()) {
          loopFailures_.push_back(UnitLoopFailure{track, {}, msg});
          it = loopFailures_.end() - 1;
        }
        if (std::find(it->nodes.begin(), it->nodes.end(), id) == it->nodes.end()) it->nodes.push_back(id);
      }
    }
    return compileError(sr.diagnostics.front().code, who + sr.diagnostics.front().message);
  }
  CompiledUnit cu;
  for (const Diagnostic& d : sr.schedule.warnings) cu.warnings.push_back(d.message);
  cu.ops = static_cast<uint32_t>(sr.schedule.ops.size());
  cu.inBus = upv.inBus;
  // IG.1-2: a unit whose notes are only read (the newest note, a reduced note output: voice terminals, no per-voice
  // processing) may schedule no voice stage at all: it then runs as a plain unit (its notes reach it reduced anyway).
  cu.voices = upv.voices && std::any_of(sr.schedule.stages.begin(), sr.schedule.stages.end(),
                                               [](const graph::Stage& st) { return st.poly == graph::Poly::Voice; });
  cu.maxVoices = cu.voices ? polyphonyOf(opt_, g, partition_.units[u]) : 0u;
  {  // VP.4: whether the unit takes note events (a voice unit, or a plain one: an instrument plugin)
    const uint32_t vt = partition_.units[u].voiceTrack;
    cu.eventSlotted = vt != graph::kNone && g.tracks[vt].eventSlot != graph::kNone;
  }
  cu.steal = cu.voices ? stealOf(g, partition_.units[u]) : -1;
  if (cu.voices) cu.choke = chokeOf(g, partition_.units[u]);
  for (uint32_t t : partition_.units[u].tracks) cu.memberIds.push_back(g.tracks[t].id);
  std::sort(cu.memberIds.begin(), cu.memberIds.end());
  for (uint32_t b : upv.inBus) {
    cu.inKeys.push_back(busKeys_[b]);
    cu.inTypes.push_back(busTypes_[b]);
    cu.readKeys.push_back(busKeys_[b]);
    cu.busNumbers.emplace_back(b, busKeys_[b]);
  }
  for (uint32_t b : upv.outBus) {
    cu.writeKeys.push_back(busKeys_[b]);
    cu.busNumbers.emplace_back(b, busKeys_[b]);
  }
  std::sort(cu.readKeys.begin(), cu.readKeys.end());
  std::sort(cu.writeKeys.begin(), cu.writeKeys.end());
  for (const ProjectParamLink& l : opt_.paramLinks)
    if (l.track < g.tracks.size() && partition_.unitOf[l.track] == u)
      cu.links.emplace_back("t" + std::to_string(g.tracks[l.track].id) + "__" + l.param, l.projectParam);
  {  // T6.2: the latency it reports per bus it writes, and the buses whose reads the program compensates
    const TypedPatch& tp = opt.value();
    const std::vector<double> lat = pathLatency(tp);
    std::vector<NodeIndex> outs;
    for (NodeIndex n = 0; n < tp.patch.nodeCount(); ++n) {
      if (tp.patch.node(n).kind != NodeKind::Output) continue;
      const uint32_t b = parseBusName(tp.patch.nodeName(n));
      if (b < busKeys_.size()) cu.outLatency.emplace_back(busKeys_[b], arrivalLatency(tp, lat, n)), outs.push_back(n);
    }
    for (const ProjectWire& w : g.wires) {
      if (w.kind == WireKind::Modulation || partition_.unitOf[w.to.track] != u || partition_.unitOf[w.from.track] == u) continue;
      const std::string k = busKey(g, w.from);
      if (std::find(cu.compensatedKeys.begin(), cu.compensatedKeys.end(), k) == cu.compensatedKeys.end())
        cu.compensatedKeys.push_back(k);
    }
    // T6.2b: the unit's sources. Every clip slot its patch plays (a clipPlayer's constant), shifted by T of the member
    // whose patch plays it (the lowering puts a track's clipPlayer at its patch's top level; elsewhere: 0).
    const AtomId clipAtom = atomId("clipPlayer");
    auto slotOf = [&](const Patch& p, const Adjacency& adj, NodeIndex n, uint32_t port = 0) -> uint32_t {
      const WireIndex w = adj.driver[p.flatInput(n, port)];
      if (w == kNone || p.node(p.wire(w).from.node).kind != NodeKind::Const) return kNone;
      const double v = p.constant(p.wire(w).from.node).value();
      return v >= 0.0 && v < 4294967295.0 ? static_cast<uint32_t>(v) : kNone;
    };
    std::vector<std::pair<uint32_t, double>> memberSlot;  // (slot, T) from the members' own patches
    for (uint32_t t : partition_.units[u].tracks) {
      const Patch& tp2 = *g.tracks[t].patch;
      const Adjacency adj = tp2.adjacency();
      for (NodeIndex n = 0; n < tp2.nodeCount(); ++n)
        if (tp2.node(n).kind == NodeKind::Atom && tp2.node(n).atom == clipAtom)
          if (const uint32_t s = slotOf(tp2, adj, n); s != kNone) memberSlot.emplace_back(s, target[t]);
      if (target[t] >= 0.5) cu.trackShift.emplace_back(g.tracks[t].id, target[t]);
    }
    const Adjacency adj = tp.patch.adjacency();
    const AtomId tapAtom = atomId("signal_tap"), traceAtom = atomId("trace_tap");  // (the slot: the last input, the first)
    for (NodeIndex n = 0; n < tp.patch.nodeCount(); ++n) {
      if (tp.patch.node(n).kind != NodeKind::Atom) continue;
      if (const AtomId a = tp.patch.node(n).atom; a == tapAtom || a == traceAtom)  // VS.11
        if (const uint32_t s = slotOf(tp.patch, adj, n, a == tapAtom ? dsp::kSignalTapChannels : 0u); s != kNone) cu.tapLatency.emplace_back(s, lat[n]);
      if (tp.patch.node(n).atom != clipAtom) continue;
      const uint32_t s = slotOf(tp.patch, adj, n);
      if (s == kNone || std::any_of(cu.clipShift.begin(), cu.clipShift.end(), [&](const auto& x) { return x.first == s; })) continue;
      double shift = 0.0;
      for (const auto& [ms, mt] : memberSlot)
        if (ms == s) shift = std::max(shift, mt);
      cu.clipShift.emplace_back(s, shift);
    }
    if (partition_.units[u].voiceTrack != kNone) cu.eventShift = target[partition_.units[u].voiceTrack];
    // VS.15: the lanes' (only a unit with something latent in it pays).
    const double least = kLeastParamLatency * opt_.sampleRate;
    if (!cu.links.empty() && std::any_of(lat.begin(), lat.end(), [&](double x) { return x >= least; })) {
      const std::vector<double> place = soundPlace(tp, lat, outs);
      std::unordered_map<std::string_view, NodeIndex> params;
      for (NodeIndex n = 0; n < tp.patch.nodeCount(); ++n)
        if (tp.patch.node(n).kind == NodeKind::Param) params.emplace(tp.patch.nodeName(n), n);
      for (const ProjectParamLink& l : opt_.paramLinks) {  // (cu.links without a shadow's: one lane, the heard track's place)
        if (l.track >= g.tracks.size() || partition_.unitOf[l.track] != u || g.tracks[l.track].shadow) continue;
        if (const auto it = params.find("t" + std::to_string(g.tracks[l.track].id) + "__" + l.param); it != params.end())
          if (const double x = place[it->second]; x >= least && std::isfinite(x)) cu.paramLatency.emplace_back(l.projectParam, x);
      }
    }
  }
  cu.idleAfterBlocks = idleAfterBlocks(opt.value(), opt_.maxBlockFrames, globalRampFrames(sr.schedule));
  const uint64_t salt = std::bit_cast<uint64_t>(opt_.sampleRate) ^ (uint64_t{opt_.maxBlockFrames} << 1) ^
                        (uint64_t{voiceGroupsOf(cu)} << 33) ^ (uint64_t{cu.maxVoices} << 45);
  cu.key = unitHash(opt.value(), salt);
  cu.typed = std::make_shared<const TypedPatch>(std::move(opt.value()));
  cu.schedule = std::make_shared<const Schedule>(std::move(sr.schedule));
  cu.frontEndMs = msSince(t0);
  cu.composeMs = composeMs, cu.inferMs = inferMs, cu.optimiseMs = optimiseMs, cu.scheduleMs = scheduleMs;
  return cu;
}

Result<UnitImage> ProjectCompiler::bind(uint32_t u, std::unique_ptr<ProgramImage> image) const {
  if (u >= units_.size() || image == nullptr) return compileError(ErrorCode::InvalidArgument, "bind: bad unit or image");
  const CompiledUnit& cu = units_[u];
  const graph::Patch& patch = scheduledPatch(cu);
  const ImageInterface& io = image->io();
  UnitImage ui;
  ui.key = cu.key;
  ui.schedule = cu.schedule;  // VS.49
  ui.idleAfterBlocks = cu.idleAfterBlocks;
  for (const IoSlot& s : io.globalIn) {
    if (s.ordinal >= cu.inBus.size()) return compileError(ErrorCode::InvalidArgument, "bind: an input without a bus");
    ui.in.push_back(BusRef{cu.inBus[s.ordinal], s.channel});
  }
  for (const IoSlot& s : io.globalOut) {
    uint32_t b = s.isExport ? kNoBus : graph::parseBusName(patch.nodeName(s.node));
    if (b != kNoBus && !cu.busRemap.empty()) b = b < cu.busRemap.size() ? cu.busRemap[b] : kNoBus;
    ui.out.push_back(BusRef{b, b == kNoBus ? uint16_t{0} : s.channel});
  }
  if (cu.voices) {
    ui.voiceSlots.doneSlot = findVoiceSlot(io, patch, "done");
    for (uint32_t s = 0; s < io.voiceOut.size() && s < 32; ++s)
      if (std::string_view(patch.nodeName(io.voiceOut[s].node)).starts_with("vmon_")) ui.voiceSlots.monitorMask |= 1u << s;
  }
  for (const auto& [name, param] : cu.links) {
    bool found = false;
    for (uint32_t i = 0; i < io.params.size(); ++i)
      if (patch.nodeName(io.params[i].node) == name) {
        ui.paramLinks.emplace_back(i, param);
        found = true;
      }
    if (!found) return compileError(ErrorCode::NotFound, "bind: no param '" + name + "' (a linked param must exist)");
  }
  // BR.C: the analysis taps its ops write (a skipped idle unit writes them silence: ProjectProgram "Idle units").
  const Resources* res = res_ != nullptr ? res_ : opt_.resources;
  for (const graph::Op& op : cu.schedule->ops)
    if (op.kind == graph::OpKind::Kernel && op.resource != graph::kNone && res != nullptr &&
        dsp::kernelInfo(op.kernel).resource == dsp::Resource::SignalTap && op.resource < res->signalTaps.size())
      if (TapRing* t = res->signalTaps[op.resource];
          t != nullptr && std::find(ui.signalTaps.begin(), ui.signalTaps.end(), t) == ui.signalTaps.end())
        ui.signalTaps.push_back(t);
  // T2.6-fix4: the owners of everything this unit's ops read or write outside the image. Every kind is asked (the owner
  // answers null for what it does not own). BR22.G: a list of kinds here lacked Sample, so a deleted instance's sample
  // slot (a Sampler's sample, a convolution engine) was freed under the image still playing it.
  if (opt_.keepAlive) {
    std::vector<std::pair<dsp::Resource, uint32_t>> seen;
    for (const graph::Op& op : cu.schedule->ops) {
      if ((op.kind != graph::OpKind::Kernel && op.kind != graph::OpKind::Plugin) || op.resource == graph::kNone) continue;
      // SW.1 (review SW-B-01): a plugin op's slot lives while an image that calls it does.
      const dsp::Resource kind =
          op.kind == graph::OpKind::Plugin ? dsp::Resource::Plugin : dsp::kernelInfo(op.kernel).resource;
      if (kind == dsp::Resource::None) continue;
      if (std::find(seen.begin(), seen.end(), std::pair(kind, op.resource)) != seen.end()) continue;
      seen.emplace_back(kind, op.resource);
      if (std::shared_ptr<const void> owner = opt_.keepAlive(kind, op.resource)) ui.keepAlive.push_back(std::move(owner));
    }
  }
  if (graphCurveOwner_) ui.keepAlive.push_back(graphCurveOwner_);  // GU.1: the graph's own curve slots
  if (opt_.onBind)  // T4.4-fix1: probe taps / cost meter; their owner lives as long as the image (M4 review H2, L4)
    if (std::shared_ptr<const void> owner = opt_.onBind(u, cu, *image)) ui.keepAlive.push_back(std::move(owner));
  ui.image = std::move(image);
  return ui;
}

Result<UnitImage> ProjectCompiler::makeImage(uint32_t u, const UnitBackend& backend) {
  CompiledUnit& cu = units_[u];
  const auto t0 = std::chrono::steady_clock::now();
  const uint32_t groups = voiceGroupsOf(cu);
  Result<std::unique_ptr<ProgramImage>> img = [&]() -> Result<std::unique_ptr<ProgramImage>> {
    const Resources* res = res_ != nullptr ? res_ : opt_.resources;  // GU.1: the graph's curve slots when given none
    if (backend.fn != nullptr) return backend.fn(backend.user, *cu.schedule, opt_.maxBlockFrames, groups, res);
    InterpretOptions io;
    io.maxBlockFrames = opt_.maxBlockFrames;
    io.maxVoiceGroups = groups;
    io.resources = res;
    return buildInterpreted(*cu.schedule, io);
  }();
  if (!img.ok()) return compileError(img.error().code, "unit '" + partition_.units[u].name + "': " + img.error().message);
  cu.buildMs = msSince(t0);
  return bind(u, std::move(img.value()));
}

std::vector<UnitLatency> ProjectCompiler::latencies() const {
  std::vector<UnitLatency> out(units_.size());
  auto index = [&](const std::string& key) -> uint32_t {
    for (uint32_t b = 0; b < busKeys_.size(); ++b)
      if (busKeys_[b] == key) return b;
    return kNoBus;
  };
  for (uint32_t u = 0; u < units_.size(); ++u) {
    for (const auto& [key, frames] : units_[u].outLatency)
      if (const uint32_t b = index(key); b != kNoBus) out[u].out.emplace_back(b, frames);
    for (const std::string& key : units_[u].compensatedKeys)
      if (const uint32_t b = index(key); b != kNoBus) out[u].compensated.push_back(b);
    out[u].clips = units_[u].clipShift;  // T6.2b
    out[u].eventShift = units_[u].eventShift;
    out[u].trackShift = units_[u].trackShift;
    out[u].taps = units_[u].tapLatency;  // VS.11
    out[u].params = units_[u].paramLatency;  // VS.15
  }
  return out;
}

uint32_t ProjectCompiler::unitOf(const graph::Schedule* s) const noexcept {
  for (uint32_t u = 0; u < units_.size(); ++u)
    if (units_[u].schedule.get() == s) return u;
  return kNoUnit;
}

uint32_t ProjectCompiler::imageVoiceGroups(uint32_t u) const noexcept {
  return u < units_.size() ? voiceGroupsOf(units_[u]) : 1u;
}

std::string ProjectCompiler::busKey(const graph::ProjectGraph& g, const graph::ProjectPort& p) {
  return (p.track < g.tracks.size() ? std::to_string(g.tracks[p.track].id) : std::string("?")) + ":" + p.port;
}

Result<ProjectBuild> ProjectCompiler::buildFrom(const graph::ProjectGraph& g, graph::ProjectPartition partition) {
  partition_ = std::move(partition);
  units_.clear();
  busTypes_.assign(partition_.buses.size(), graph::PortType{});
  busKeys_.clear();
  for (const graph::ProjectBus& b : partition_.buses) busKeys_.push_back(busKey(g, b.source));
  ProjectBuild out;
  for (uint32_t u = 0; u < partition_.units.size(); ++u) {
    auto cu = compileUnit(g, u, nullptr);
    if (!cu.ok()) return cu.error();
    for (uint32_t b = 0; b < partition_.buses.size(); ++b)
      if (partition_.buses[b].producer == u) busTypes_[b] = graph::busType(*cu.value().typed, b);
    units_.push_back(std::move(cu.value()));
    auto img = makeImage(u, opt_.backend);
    if (!img.ok()) return img.error();
    out.images.push_back(std::move(img.value()));
    const graph::ProjectUnit& pu = partition_.units[u];
    UnitLayout ul;
    ul.name = pu.name;
    ul.voices = units_[u].voices;
    ul.voice = voiceConfigOf(opt_, units_[u]);
    ul.eventSlot = pu.voiceTrack != graph::kNone ? g.tracks[pu.voiceTrack].eventSlot : kNoSlot;
    out.layout.units.push_back(std::move(ul));
  }
  for (uint32_t b = 0; b < partition_.buses.size(); ++b) {
    out.layout.busWidth.push_back(std::max<uint16_t>(busTypes_[b].width, 1));
    out.layout.busProducer.push_back(partition_.buses[b].producer);
  }
  out.layout.outputBus = partition_.outputBus;
  out.layout.busKey = busKeys_;
  out.partition = partition_;
  return out;
}

Result<TopologyBuild> ProjectCompiler::rebuild(const graph::ProjectGraph& g, std::span<const uint32_t> dirtyTracks,
                                               const UnitBackend* backend, bool continueUnits) {
  typeFailures_.clear();
  loopFailures_.clear();
  if (units_.empty()) return compileError(ErrorCode::InvalidArgument, "rebuild before build");
  if (whole_) return compileError(ErrorCode::Unsupported, "rebuild of a whole-project build");
  auto part = graph::partitionProject(g);
  if (!part.ok()) return part.error();
  // Keep the previous project until everything compiled.
  graph::ProjectPartition oldPartition = std::move(partition_);
  std::vector<CompiledUnit> oldUnits = std::move(units_);
  std::vector<graph::PortType> oldTypes = std::move(busTypes_);
  std::vector<std::string> oldKeys = std::move(busKeys_);
  units_.clear();
  auto restore = [&] {
    partition_ = std::move(oldPartition);
    units_ = std::move(oldUnits);
    busTypes_ = std::move(oldTypes);
    busKeys_ = std::move(oldKeys);
  };
  partition_ = std::move(part.value());
  busTypes_.assign(partition_.buses.size(), graph::PortType{});
  busKeys_.clear();
  for (const graph::ProjectBus& b : partition_.buses) busKeys_.push_back(busKey(g, b.source));
  std::vector<uint32_t> dirtyIds;
  for (uint32_t t : dirtyTracks)
    if (t < g.tracks.size()) dirtyIds.push_back(g.tracks[t].id);
  auto keyIndex = [&](const std::string& k) -> uint32_t {
    for (uint32_t b = 0; b < busKeys_.size(); ++b)
      if (busKeys_[b] == k) return b;
    return kNoBus;
  };
  auto oldKeyIndex = [&](const std::string& k) -> uint32_t {
    for (uint32_t b = 0; b < oldKeys.size(); ++b)
      if (oldKeys[b] == k) return b;
    return kNoBus;
  };
  const UnitBackend& be = backend != nullptr ? *backend : opt_.backend;
  TopologyBuild out;
  std::vector<uint8_t> oldTaken(oldUnits.size(), 0);
  for (uint32_t u = 0; u < partition_.units.size(); ++u) {
    const graph::ProjectUnit& pu = partition_.units[u];
    std::vector<uint32_t> members;
    for (uint32_t t : pu.tracks) members.push_back(g.tracks[t].id);
    std::sort(members.begin(), members.end());
    std::vector<std::string> reads, writes;
    for (uint32_t b = 0; b < partition_.buses.size(); ++b) {
      const graph::ProjectBus& pb = partition_.buses[b];
      if (pb.producer == u) writes.push_back(busKeys_[b]);
      if (std::find(pb.readers.begin(), pb.readers.end(), u) != pb.readers.end()) reads.push_back(busKeys_[b]);
    }
    std::sort(reads.begin(), reads.end());
    std::sort(writes.begin(), writes.end());
    // T4.12-fix1: an instrument unit whose polyphony changed does not continue its old unit (a new VoiceEngine).
    // BR22.M: polyphony, stealing and choke are a voice unit's only (a plain one, an instrument plugin's, reports 0, −1
    // and none whatever its track says, so it was replaced at every topology change).
    const uint32_t poly = polyphonyOf(opt_, g, pu);
    uint32_t from = kNoUnit;
    for (uint32_t o = 0; o < oldUnits.size() && from == kNoUnit && continueUnits; ++o)
      if (!oldTaken[o] && oldUnits[o].memberIds == members &&
          oldUnits[o].eventSlotted == (pu.voiceTrack != graph::kNone && g.tracks[pu.voiceTrack].eventSlot != graph::kNone) &&
          (!oldUnits[o].voices || (oldUnits[o].maxVoices == poly && oldUnits[o].steal == stealOf(g, pu) &&
                                   oldUnits[o].choke == chokeOf(g, pu))))  // DR.1: other choke groups: a new VoiceEngine
        from = o;
    bool reuse = from != kNoUnit && oldUnits[from].readKeys == reads && oldUnits[from].writeKeys == writes;
    for (uint32_t id : members) reuse = reuse && std::find(dirtyIds.begin(), dirtyIds.end(), id) == dirtyIds.end();
    if (reuse) {  // its inputs must still have the types it was compiled against
      const CompiledUnit& ou = oldUnits[from];
      for (size_t k = 0; k < ou.inKeys.size() && reuse; ++k) {
        const uint32_t b = keyIndex(ou.inKeys[k]);
        reuse = b != kNoBus && busTypes_[b].kind == ou.inTypes[k].kind && busTypes_[b].width == ou.inTypes[k].width;
      }
    }
    if (reuse) {  // and the same param links (the running image's links cannot change without a new image)
      std::vector<std::pair<std::string, uint32_t>> links;
      for (const ProjectParamLink& l : opt_.paramLinks)
        if (l.track < g.tracks.size() && partition_.unitOf[l.track] == u)
          links.emplace_back("t" + std::to_string(g.tracks[l.track].id) + "__" + l.param, l.projectParam);
      auto old = oldUnits[from].links;
      std::sort(links.begin(), links.end());
      std::sort(old.begin(), old.end());
      reuse = links == old;
    }
    TopologyUnit tu;
    if (reuse) {
      CompiledUnit cu = oldUnits[from];  // a copy: the old project stays intact until the build succeeds
      for (size_t k = 0; k < cu.inKeys.size(); ++k) cu.inBus[k] = keyIndex(cu.inKeys[k]);
      uint32_t maxNum = 0;
      for (const auto& [num, key] : cu.busNumbers) maxNum = std::max(maxNum, num);
      cu.busRemap.assign(maxNum + 1, kNoBus);
      for (const auto& [num, key] : cu.busNumbers) cu.busRemap[num] = keyIndex(key);
      for (uint32_t b = 0; b < partition_.buses.size(); ++b)
        if (partition_.buses[b].producer == u) {
          const uint32_t ob = oldKeyIndex(busKeys_[b]);
          busTypes_[b] = ob != kNoBus ? oldTypes[ob] : graph::PortType{};
        }
      units_.push_back(std::move(cu));
      ++out.reused;
    } else {
      const graph::StateLayout* previous = from != kNoUnit ? &oldUnits[from].schedule->state : nullptr;
      auto cu = compileUnit(g, u, previous);
      if (!cu.ok()) {
        restore();
        return cu.error();
      }
      for (uint32_t b = 0; b < partition_.buses.size(); ++b)
        if (partition_.buses[b].producer == u) busTypes_[b] = graph::busType(*cu.value().typed, b);
      units_.push_back(std::move(cu.value()));
      // BR22.M: a unit that gains or loses its voices (an instrument plugin added, removed or undone) is a new unit: the
      // program gives a VoiceEngine to a unit when it makes it, never later.
      if (from != kNoUnit && units_[u].voices != oldUnits[from].voices) from = kNoUnit;
      auto img = makeImage(u, be);
      if (!img.ok()) {
        restore();
        return img.error();
      }
      tu.hasImage = true;
      tu.image = std::move(img.value());
      ++out.compiled;
    }
    tu.from = from;
    if (from != kNoUnit) oldTaken[from] = 1;
    UnitLayout ul;
    ul.name = pu.name;
    ul.voices = units_[u].voices;
    ul.voice = voiceConfigOf(opt_, units_[u]);
    ul.eventSlot = pu.voiceTrack != graph::kNone ? g.tracks[pu.voiceTrack].eventSlot : kNoSlot;
    out.layout.units.push_back(std::move(ul));
    out.units.push_back(std::move(tu));
  }
  for (uint32_t b = 0; b < partition_.buses.size(); ++b) {
    out.layout.busWidth.push_back(std::max<uint16_t>(busTypes_[b].width, 1));
    out.layout.busProducer.push_back(partition_.buses[b].producer);
  }
  out.layout.outputBus = partition_.outputBus;
  out.layout.busKey = busKeys_;
  out.partition = partition_;
  return out;
}

void ProjectCompiler::adoptGraphCurves(const graph::ProjectGraph& g) {  // GU.1
  res_ = nullptr;
  graphCurveOwner_.reset();
  if (g.curveSlots.empty() || (opt_.resources != nullptr && !opt_.resources->curves.empty())) return;
  graphRes_ = opt_.resources != nullptr ? *opt_.resources : Resources{};
  graphCurves_ = g.curveSlots;
  graphRes_.curves = graphCurves_;
  graphCurveOwner_ = g.curveOwner;
  res_ = &graphRes_;
}

Result<ProjectBuild> ProjectCompiler::build(const graph::ProjectGraph& g) {
  typeFailures_.clear();
  loopFailures_.clear();
  adoptGraphCurves(g);
  auto part = graph::partitionProject(g);
  if (!part.ok()) return part.error();
  whole_ = false;
  return buildFrom(g, std::move(part.value()));
}

Result<ProjectBuild> ProjectCompiler::buildWhole(const graph::ProjectGraph& g) {
  typeFailures_.clear();
  loopFailures_.clear();
  adoptGraphCurves(g);
  auto part = graph::wholeProject(g);
  if (!part.ok()) return part.error();
  whole_ = true;
  return buildFrom(g, std::move(part.value()));
}

Result<std::vector<UnitUpdate>> ProjectCompiler::update(const graph::ProjectGraph& g, std::span<const uint32_t> tracks,
                                                        const UnitBackend* backend) {
  typeFailures_.clear();
  loopFailures_.clear();
  adoptGraphCurves(g);  // GU.1
  if (units_.empty()) return compileError(ErrorCode::InvalidArgument, "update before build");
  // The partition only depends on tracks, wires and roles: O(tracks + wires).
  auto part = whole_ ? graph::wholeProject(g) : graph::partitionProject(g);
  if (!part.ok()) return part.error();
  if (part.value().unitOf.size() != partition_.unitOf.size() || !sameUnits(part.value(), partition_))
    return compileError(ErrorCode::Unsupported, "the edit changed the project topology: rebuild");
  // SW.B3: the same partition by index is not the same project when tracks moved (a reorder keeps every index list
  // alike): each unit must hold the same tracks (ids) and each bus the same source, else a unit would be compiled from
  // another track's patch into this unit's slot (its state, event slot and buses: wrong or silent output).
  {
    std::vector<uint32_t> ids;
    for (uint32_t u = 0; u < partition_.units.size(); ++u) {
      ids.clear();
      for (uint32_t t : part.value().units[u].tracks) ids.push_back(g.tracks[t].id);
      std::sort(ids.begin(), ids.end());
      if (ids != units_[u].memberIds) return compileError(ErrorCode::Unsupported, "the edit moved tracks: rebuild");
    }
    for (uint32_t b = 0; b < partition_.buses.size(); ++b)
      if (busKey(g, part.value().buses[b].source) != busKeys_[b])
        return compileError(ErrorCode::Unsupported, "the edit moved tracks: rebuild");
  }
  std::vector<uint32_t> dirty;
  for (uint32_t t : tracks) {
    if (t >= partition_.unitOf.size()) return compileError(ErrorCode::InvalidArgument, "update: no track " + std::to_string(t));
    const uint32_t u = partition_.unitOf[t];
    if (std::find(dirty.begin(), dirty.end(), u) == dirty.end()) dirty.push_back(u);
  }
  // T4.12-fix1: a changed polyphony needs a new VoiceEngine for that unit: a topology change (before anything compiles).
  for (uint32_t u = 0; u < partition_.units.size(); ++u)
    if (units_[u].voices && (polyphonyOf(opt_, g, partition_.units[u]) != units_[u].maxVoices ||
                             stealOf(g, partition_.units[u]) != units_[u].steal ||
                             chokeOf(g, partition_.units[u]) != units_[u].choke))
      return compileError(ErrorCode::Unsupported, "the polyphony of unit '" + partition_.units[u].name + "' changed: rebuild");
  std::sort(dirty.begin(), dirty.end());
  std::vector<UnitUpdate> out;
  // WI.1: all or nothing. A unit replaced before a later one fails gets its previous compile back: its new image is
  // never returned, so the program still runs the old one, and the next update / rebuild must schedule against (and
  // compare keys with) what runs.
  std::vector<std::pair<uint32_t, CompiledUnit>> replaced;
  auto undo = [&](Error e) -> Error {
    for (auto& [u, cu] : replaced) units_[u] = std::move(cu);
    return e;
  };
  for (uint32_t u : dirty) {
    auto cu = compileUnit(g, u, &units_[u].schedule->state);
    if (!cu.ok()) return undo(cu.error());
    if (cu.value().voices != units_[u].voices)  // BR22.M: the unit gains or loses its voice context: a new unit
      return undo(compileError(ErrorCode::Unsupported, "unit '" + partition_.units[u].name + "' changes between voices and none: rebuild"));
    for (uint32_t b = 0; b < partition_.buses.size(); ++b)
      if (partition_.buses[b].producer == u) {
        const graph::PortType t = graph::busType(*cu.value().typed, b);
        if (t.kind != busTypes_[b].kind || t.width != busTypes_[b].width)
          return undo(compileError(ErrorCode::Unsupported, "the edit changed the kind or width of " + graph::busName(b) + ": rebuild"));
      }
    UnitUpdate upd;
    upd.unit = u;
    if (cu.value().key == units_[u].key && cu.value().links == units_[u].links) {  // (VS.49: a running image's links stay as they are)
      upd.unchanged = true;
      out.push_back(std::move(upd));
      continue;
    }
    replaced.emplace_back(u, std::move(units_[u]));
    units_[u] = std::move(cu.value());
    auto img = makeImage(u, backend != nullptr ? *backend : opt_.backend);
    if (!img.ok()) return undo(img.error());
    upd.image = std::move(img.value());
    out.push_back(std::move(upd));
  }
  return out;
}

}  // namespace pq::engine
