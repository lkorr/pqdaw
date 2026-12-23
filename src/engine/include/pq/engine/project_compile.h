#pragma once

// The per-unit compile driver (T1.x-arch1): ProjectGraph (pq/graph/project.h) → partition → per unit: compose →
// infer → optimise → schedule → image (the interpreter by default; any backend through UnitBackend, e.g. the JIT) →
// UnitImage with its bus bindings, ready for ProjectProgram::publish. Not RT-safe: the compiler thread.
//
//   build(graph)          every unit, in dependency order (a consumer's root-input types come from its producers'
//                         compiled bus types). Returns the ProjectLayout for ProjectProgram::create and one image per
//                         unit. buildWhole() compiles the same graph as ONE unit (graph::wholeProject), the reference
//                         a per-unit project must match.
//   update(graph, tracks[, backend])  an edit of those tracks' patches (same tracks, wires, port names): recomposes and recompiles
//                         ONLY the units holding them, scheduled against each unit's previous state layout (so the
//                         swap's state transfer is a few memcpys), and returns their new images. A unit whose
//                         compile-cache key (graph::unitHash of the optimised unit + sample rate, block size, voice
//                         groups, polyphony; the backend is not part of it: T1b.4's disk cache adds it) is unchanged is
//                         reported `unchanged` without an image. If the edit changed the topology — a different
//                         partition, a bus whose kind/width changed, (T4.12-fix1) an instrument unit's polyphony, or
//                         (SW.B3) moved tracks (a unit holding other track ids, a bus another source, though the index
//                         lists match) — it returns ErrorCode::Unsupported: rebuild the project (T3.17 does a project-level swap then).
//                         On any error (WI.1) every unit keeps its previous compile (none of the new images was
//                         returned, so the program still runs the old ones).
//   bind(unit, image)     binds another image of a unit's current schedule (the JIT image compiled in the background
//                         after the interpreter one was published: T1b.5's live swap uses exactly this).
//   rebuild(graph, dirty) a topology edit (T3.17: tracks added or removed, re-routing, merges): re-partitions and
//                         returns a TopologyBuild for ProjectProgram::publishTopology. A unit whose member tracks,
//                         bus connections (by bus key "<track id>:<port>") and input bus types are unchanged and none
//                         of whose tracks is in `dirty` is REUSED: nothing is compiled, it continues as it runs. Every
//                         other unit is compiled; a unit with the same member tracks as before continues that unit
//                         (its schedule against the previous state layout: a T1.9 swap with state transfer), a unit
//                         with a new member set (a new track, a merge or a split) starts as a new unit (fresh state).
//                         T4.12-fix1: so does an instrument unit whose polyphony changed (a running unit's VoiceEngine
//                         keeps the lanes it was prepared with: the new one gets its own; its voices and state restart).
//                         BR22.M: and a unit that gains or loses its voices (an instrument plugin added or undone:
//                         update() asks for a rebuild); an instrument plugin's unit, which has none, continues.
//                         On error the compiler keeps its previous project.
// Every layout this driver makes carries ProjectLayout::busKey.
// T6.2 (PDC): each compiled unit records the latency it reports per bus it writes (graph::pathLatency) and which
// buses it reads through audio wires (CompiledUnit::outLatency / compensatedKeys); latencies() hands them to
// engine::planCompensation. Inside a MERGED unit (sidechain / modulation / SCC merges) the audio wires into each member
// track are aligned at compose time: a first front end (compose → infer → optimise) locates each internal wire's
// source and its path latency; when the wires into a track arrive at different latencies, the unit is composed again
// with a `latency` node on each early wire (graph::composeUnit's wireDelay) — only misaligned merged units pay that.
// Modulation wires are never delayed. T6.2b: a member's own sources wait for that audio too: its internal shift T(t)
// (the latest arrival into it; 0 in a unit of one track) is reported per clip slot it plays and for the instrument's
// notes (CompiledUnit::clipShift / eventShift), and the program delays them by A_u + T(t) (latency_plan.h).
// Front-end and build times are reported per unit (CompiledUnit), measured with the steady clock.

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "pq/core/result.h"
#include "pq/engine/interpreter.h"
#include "pq/engine/latency_plan.h"
#include "pq/engine/program_image.h"
#include "pq/engine/project_program.h"
#include "pq/engine/voices.h"
#include "pq/graph/infer.h"
#include "pq/graph/inspect.h"
#include "pq/graph/project.h"
#include "pq/graph/schedule.h"

namespace pq::engine {

// Schedule → image. fn null: the interpreter (buildInterpreted). The JIT plugs in with a function that calls
// jit::Compiler::compile (the engine never includes jit).
struct UnitBackend {
  Result<std::unique_ptr<ProgramImage>> (*fn)(void* user, const graph::Schedule& schedule, uint32_t maxBlockFrames,
                                              uint32_t maxVoiceGroups, const Resources* resources) = nullptr;
  void* user = nullptr;
  // T1b.x-perf (QUESTIONS Q111 option C), optional, for background builds (BackgroundCompiler): a quicker FIRST image
  // of the same output (the JIT's voice groups without pair functions). Sets *refine when the image is such a first
  // one and `fn` would build a better final one; false when it already is the final image (a cache hit, nothing to
  // pair). Null: `fn` only.
  Result<std::unique_ptr<ProgramImage>> (*quick)(void* user, const graph::Schedule& schedule, uint32_t maxBlockFrames,
                                                 uint32_t maxVoiceGroups, const Resources* resources,
                                                 bool* refine) = nullptr;
};

// A project param bound to a unit param: `param` is the param's flattened name inside the track patch (e.g.
// "cutoff", or "eq__gain" for a param of the device call `eq`); the unit's name for it is "t<id>__" + param.
struct ProjectParamLink {
  uint32_t track = graph::kNone;
  std::string param;
  uint32_t projectParam = 0;
};

struct CompiledUnit;

struct ProjectCompileOptions {
  double sampleRate = 48000.0;
  uint32_t maxBlockFrames = 1024;
  VoiceConfig voice;                    // instrument units: polyphony (maxVoiceGroups = voiceGroupsFor(maxVoices)); a
                                        // unit's instrument track overrides maxVoices with ProjectTrack::maxVoices > 0
  const Resources* resources = nullptr; // must outlive the images
  bool visualMode = true;               // delay-free cycles (also between merged tracks) get a z1 + warning
  bool sleep = true;                    // T1.x-silence: sleep plans (graph::ScheduleOptions::sleep; false: never sleep)
  bool paramRamps = true;               // TX.smooth: graph::ScheduleOptions::paramRamps (false: benchmarks' A/B only)
  // FD.1 / FD.1b: graph::ScheduleOptions::maxLoopSubBlock and runtimeLoopBounds (1 / false: references, A/B only).
  uint32_t maxLoopSubBlock = 0;
  bool runtimeLoopBounds = true;
  bool voiceCones = true;               // DQ.1a: graph::ScheduleOptions::voiceCones (false: A/B, references)
  UnitBackend backend;
  std::vector<ProjectParamLink> paramLinks;
  // T2.6-fix4 (optional): the owner of resource `index` of `kind` (every kind an op of the unit names is asked, SW.1: a
  // plugin op's slot index as Plugin; null: not owned, e.g. a built-in table), kept alive by every image
  // that reads it (UnitImage::keepAlive), so a table can be freed once no image uses it. Called by bind() (every
  // image goes through it), on whichever thread binds: the compile thread, or a background image's (T1b.5), so the
  // owner must still know the resources of every schedule that may be bound.
  std::function<std::shared_ptr<const void>(dsp::Resource kind, uint32_t index)> keepAlive;
  // T4.4-fix1 (optional): a hook every image passes through in bind() before it is returned — the compile path's and a
  // background (JIT) image's alike — so the owner can bind a cost meter (ProgramImage::bindInspect) to it.
  // T4.x-fix-safety (M4 review H2): what it returns (may be null) goes to UnitImage::keepAlive, so whatever the image
  // writes on the audio thread (a meter) lives until the program's epoch reclaimer frees the image.
  std::function<std::shared_ptr<const void>(uint32_t unit, const CompiledUnit& cu, ProgramImage& image)> onBind;
};

struct CompiledUnit {
  std::shared_ptr<const graph::TypedPatch> typed;     // optimised
  std::shared_ptr<const graph::Schedule> schedule;
  uint64_t key = 0;                // compile-cache key
  uint32_t ops = 0;                // schedule ops
  double frontEndMs = 0.0;         // compose + infer + optimise + schedule
  double composeMs = 0.0, inferMs = 0.0, optimiseMs = 0.0, scheduleMs = 0.0;  // FD.8: … by stage (the rest: latency, hash)
  double buildMs = 0.0;            // backend
  std::vector<std::string> warnings;  // scheduler warnings (inserted z1s)
  std::vector<uint32_t> inBus;        // per root `in` ordinal (graph::UnitPatch::inBus)
  std::vector<std::pair<std::string, uint32_t>> links;  // flattened param name → project param
  uint32_t idleAfterBlocks = 0;   // UnitImage::idleAfterBlocks (idleAfterBlocks())
  bool voices = false;
  bool eventSlotted = false;      // VP.4: its voice track has an event slot (a voice unit, or an instrument plugin's)
  uint32_t maxVoices = 0;         // voice units: the polyphony its images and VoiceEngine are built for (0: none)
  int32_t steal = -1;             // IG.1-2: its voice stealing (ProjectTrack::steal; −1: ProjectCompileOptions::voice's)
  std::array<uint8_t, 128> choke{};  // DR.1: its choke groups by key (ProjectTrack::choke; all 0: none)
  // Identity across topology edits (rebuild).
  std::vector<uint32_t> memberIds;          // the member tracks' ids, ascending
  std::vector<std::string> readKeys, writeKeys;  // bus keys read / written, sorted
  std::vector<graph::PortType> inTypes;     // per root `in` ordinal: the bus type it was compiled against
  std::vector<std::string> inKeys;          // per root `in` ordinal: its bus key
  std::vector<std::pair<uint32_t, std::string>> busNumbers;  // (k of a `bus<k>` name in the schedule, its bus key)
  std::vector<uint32_t> busRemap;           // k of a `bus<k>` name → the current bus index (empty: identity)
  // T6.2 (PDC; derived, never part of `key`: PF.1's cache key is the program's alone). The latency it reports per bus
  // it writes (graph::pathLatency of `typed` at its `out bus<k>`), and the buses it reads through Audio / Sidechain
  // wires (the program delays those; modulation reads stay undelayed), by bus key.
  std::vector<std::pair<std::string, double>> outLatency;
  std::vector<std::string> compensatedKeys;
  // T6.2b: its sources (UnitLatency::clips / eventShift / trackShift): (clip slot, T of its member), T of the
  // instrument member, (track id, T) of the members with T > 0.
  std::vector<std::pair<uint32_t, double>> clipShift;
  double eventShift = 0.0;
  std::vector<std::pair<uint32_t, double>> trackShift;
  std::vector<std::pair<uint32_t, double>> tapLatency;  // VS.11: UnitLatency::taps
  std::vector<std::pair<uint32_t, double>> paramLatency;  // VS.15: UnitLatency::params
};

struct ProjectBuild {
  graph::ProjectPartition partition;
  ProjectLayout layout;
  std::vector<UnitImage> images;   // per unit (layout order)
};

struct TopologyBuild {
  graph::ProjectPartition partition;
  ProjectLayout layout;
  std::vector<TopologyUnit> units;  // parallel to layout.units: for ProjectProgram::publishTopology
  uint32_t compiled = 0;            // units compiled by this rebuild
  uint32_t reused = 0;              // units reused without a compile
};

struct UnitUpdate {
  uint32_t unit = 0;
  bool unchanged = false;          // same compile-cache key: nothing to publish
  UnitImage image;                 // when !unchanged
};

// WI.1: a unit's type error blamed on one edge inside a track patch (graph::TypeBlame at blameDepth 2: the unit root's
// track call, whose NodeId is the track id, then a node of the track patch). `consumer` is the track-patch node whose
// input refused the value, `source` the track-patch node it came from (0: from outside the track patch — the unit
// root: another track's wire or a bus, when the consumer is one of the track patch's own `in`s).
struct UnitTypeFailure {
  uint32_t track = graph::kNone;  // index into graph.tracks
  uint32_t consumer = 0, source = 0;  // raw NodeIds in that track's patch (lowered: document::nodeIdFor)
  std::string message;            // the diagnostic (unformatted)
};
// BR.A: a feedback loop the scheduler refused (it crosses the voice/global boundary or an oversample region's: per
// sample it would need two rates or the voice groups and the single part to alternate), per track of the unit it
// passes through: the track-patch NodeIds of its nodes there (raw, as above; each node once). The playback link maps
// them to the document wire that closes the loop and cuts it ("Cut wires").
struct UnitLoopFailure {
  uint32_t track = graph::kNone;  // index into graph.tracks
  std::vector<uint32_t> nodes;    // raw NodeIds in that track's patch
  std::string message;            // the diagnostic (unformatted)
};

// T3.17-fix2 (idle units, pq/engine/project_program.h): whether a unit's outputs are exactly zero while every root
// input is zero and no voice sounds, and its global state then only settles: every global stateful node is a gain /
// gain_add with a constant time, and every global out / export is zero by propagation (root inputs and voice_sum are
// zero; mul / gain zero if their signal input is; add, sub, neg, abs, pack, channel, select, min, max, gain_add zero if
// all their signal inputs are; a constant 0). Returns the blocks of unchanged params after which every such gain has
// snapped onto its target (ceil(20 · time / maxBlockFrames) + 1), or 0 when the unit does not qualify. TX.smooth:
// `rampFrames` = the longest global param ramp of its schedule (graph::Schedule::ramps, 0 without any): the blocks
// cover that too (a ramp moves for rampFrames after its last change).
uint32_t idleAfterBlocks(const graph::TypedPatch& typed, uint32_t maxBlockFrames, uint32_t rampFrames = 0);
// TX.smooth: the frames of the longest param ramp in a global stage of `s` (its param_ramp's `frames`), or 0.
uint32_t globalRampFrames(const graph::Schedule& s);

class ProjectCompiler {
public:
  explicit ProjectCompiler(ProjectCompileOptions options);

  Result<ProjectBuild> build(const graph::ProjectGraph& graph);
  Result<ProjectBuild> buildWhole(const graph::ProjectGraph& graph);
  // `backend` (optional) overrides the options' backend for this compile: e.g. the interpreter for the immediate
  // image of an edit, then bind() a JIT image of unit(u).schedule compiled in the background.
  Result<std::vector<UnitUpdate>> update(const graph::ProjectGraph& graph, std::span<const uint32_t> tracks,
                                         const UnitBackend* backend = nullptr);
  Result<UnitImage> bind(uint32_t unit, std::unique_ptr<ProgramImage> image) const;
  // See the file comment. `dirtyTracks`: indices into graph.tracks whose patch changed.
  // `continueUnits` false (BR22.M): no unit continues an earlier one, every image is new: after a refused publish (the
  // program does not run what this compiler last built) or a new document (its resource slots are other objects).
  Result<TopologyBuild> rebuild(const graph::ProjectGraph& graph, std::span<const uint32_t> dirtyTracks,
                                const UnitBackend* backend = nullptr, bool continueUnits = true);
  // T6.2: per unit of the current partition (layout order), what engine::planCompensation needs: the latency of each
  // bus it writes and the buses it reads through audio wires (current bus indices). O(units · buses).
  std::vector<UnitLatency> latencies() const;
  // The project params units link to (ProjectParamLink::track indexes the graph passed next).
  void setParamLinks(std::vector<ProjectParamLink> links) { opt_.paramLinks = std::move(links); }
  // T4.4-fix1: the inspected tracks from the next compile on (update() with the track dirty recompiles its unit).
  void setOnBind(std::function<std::shared_ptr<const void>(uint32_t, const CompiledUnit&, ProgramImage&)> fn) { opt_.onBind = std::move(fn); }
  // The bus key of graph port `p` ("<track id>:<port>").
  static std::string busKey(const graph::ProjectGraph& graph, const graph::ProjectPort& p);

  // T1b.5: the unit whose current schedule is `s` (kNoUnit: none — the unit was recompiled or removed since), and the
  // voice groups its images are built with. The background JIT image of a schedule is bound and published only
  // while unitOf(schedule) finds it.
  uint32_t unitOf(const graph::Schedule* s) const noexcept;
  uint32_t imageVoiceGroups(uint32_t u) const noexcept;

  // WI.1: the type errors of the last build / buildWhole / update / rebuild, each blamed on an edge of a track patch
  // (one per blamed edge; a type error with no edge inside a track has none). Cleared when one of them starts; filled
  // only when a unit fails inference (the returned Error is the same as without it).
  const std::vector<UnitTypeFailure>& lastTypeFailures() const noexcept { return typeFailures_; }
  // BR.A: the refused feedback loops of the last build / buildWhole / update / rebuild (cleared with the type failures).
  const std::vector<UnitLoopFailure>& lastLoopFailures() const noexcept { return loopFailures_; }

  const graph::ProjectPartition& partition() const noexcept { return partition_; }
  const CompiledUnit& unit(uint32_t u) const noexcept { return units_[u]; }
  uint32_t numUnits() const noexcept { return static_cast<uint32_t>(units_.size()); }
  const ProjectCompileOptions& options() const noexcept { return opt_; }

private:
  Result<ProjectBuild> buildFrom(const graph::ProjectGraph& graph, graph::ProjectPartition partition);
  Result<CompiledUnit> compileUnit(const graph::ProjectGraph& graph, uint32_t u, const graph::StateLayout* previous);
  Result<UnitImage> makeImage(uint32_t u, const UnitBackend& backend);

  ProjectCompileOptions opt_;
  // GU.1: the Resources images are built with — opt_.resources, or a copy whose curves are the graph's own
  // (graph::ProjectGraph::curveSlots) when it gives none; graphCurveOwner_ goes into every image's keepAlive.
  Resources graphRes_;
  std::vector<const dsp::CurveSlot*> graphCurves_;
  std::shared_ptr<const void> graphCurveOwner_;
  const Resources* res_ = nullptr;
  void adoptGraphCurves(const graph::ProjectGraph& g);
  graph::ProjectPartition partition_;
  std::vector<CompiledUnit> units_;
  std::vector<graph::PortType> busTypes_;
  std::vector<std::string> busKeys_;
  std::vector<UnitTypeFailure> typeFailures_;
  std::vector<UnitLoopFailure> loopFailures_;  // BR.A
  bool whole_ = false;
};

}  // namespace pq::engine
