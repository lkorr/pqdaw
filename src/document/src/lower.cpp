// Project → graph lowering (T3.17; IR with stable ids T3.17-fix2): pq/document/lower.h describes the signal flow.
#include "pq/document/lower.h"
#include "pq/document/drum_kit.h"

#include "lane_replicate.h"

#include <algorithm>
#include <functional>
#include <deque>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <optional>
#include <numbers>
#include <span>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

#include "pq/core/automation_curve.h"
#include "pq/document/audibility.h"
#include "pq/document/devices.h"
#include "pq/document/wire_depth.h"
#include "pq/document/instrument_groups.h"
#include "pq/document/lanes.h"
#include "pq/document/main_path.h"
#include "pq/document/modules_lanes.h"
#include "pq/document/note_devices.h"
#include "pq/document/plugin_devices.h"
#include "pq/document/panel.h"
#include "pq/document/pitch_resolve.h"
#include "pq/document/scan_count.h"
#include "pq/graph/atoms.h"
#include "pq/tuning/tuning.h"
#include "pq/graph/kernel_map.h"
#include "pq/graph/patch_file.h"
#include "pq/document/meta.h"
#include "pq/meta/registry.h"
#include "pq/engine/drum_seq.h"

namespace pq::doc {

namespace {

using graph::NodeIndex;
using graph::PortRef;

enum class Kind : uint8_t { Midi, Group, Return, Master, Audio };

// A MIDI track's tuning node (T2.6-fix1).
struct TuningNode {
  TuningId id;                      // invalid: no node
  const TuningDef* def = nullptr;
  uint32_t table = 0;               // index into Resources::tunings
};

struct Node {
  const Track* track = nullptr;
  Kind kind = Kind::Midi;
  const Track* parent = nullptr;    // active parent group (main tree)
  std::vector<TuningNode> tunings;  // T2.6-fix3: one node per tuning signal its clips follow (trackTuningSignals)
};

// A lowered send (see the file comment of lower.h).
struct SendLink {
  uint32_t from = 0, to = 0;  // node indices (sender, return)
  bool pre = false;           // reads the sender's pre-fader export
  bool delayed = false;       // closes a loop: an automatic 1-sample delay
  bool conditional = false;   // lowered only while stored (return → return, or a loop)
};

struct Plan {
  std::vector<Node> nodes;
  std::unordered_map<uint32_t, uint32_t> indexOf;  // track id → node index
  std::vector<uint32_t> dest;                      // per node: the node its output feeds, or graph::kNone
  std::vector<SendLink> sends;
  uint32_t master = graph::kNone;
  // GU.1: the device params an automation lane drives (lower.h "Modulation wires": a lane makes its control driven),
  // by device id: (param, the lowest lane id on it — its site's nodes are keyed by it when no wire reaches it).
  std::unordered_map<uint32_t, std::vector<std::pair<std::string, uint32_t>>> laned;
  uint32_t laneOf(DeviceId d, std::string_view param) const noexcept {  // 0: none
    const auto it = laned.find(d.value);
    if (it == laned.end()) return 0;
    for (const auto& [name, lane] : it->second)
      if (name == param) return lane;
    return 0;
  }
  // GU.f4: the value blocks that lower as literals (lowersAsLiteral; only computed with a callee library).
  std::unordered_set<uint32_t> literal;
  bool isLiteral(DeviceId d) const noexcept { return literal.count(d.value) != 0; }
  // RT.2 (lower.h "Audio In"): each audio track's Audio In cable (Cables::audioIns), by the recording track's id.
  std::unordered_map<uint32_t, const Wire*> audioIn;
  const Wire* audioInOf(const Track& t) const noexcept {
    const auto it = audioIn.find(t.id.value);
    return it != audioIn.end() ? it->second : nullptr;
  }
  // RT.2: whether audio track `t` plays its Audio In (Ext. In, or a cable under Monitor In): its patch has the monitor
  // gate. BR22.M: a cable is heard under In only (monitorGate), so otherwise it is only exported as `rec`: no path from
  // it to the track's output, so two tracks on Resampling close no loop.
  bool hearsAudioIn(const Track& t) const noexcept {
    return t.kind == TrackKind::Audio &&
           (!t.mixer.audioIn.none() || (audioInOf(t) != nullptr && t.mixer.monitor == MonitorMode::In));
  }
};

using TableOf = std::function<uint32_t(TuningId, const TuningDef&)>;
std::unordered_set<uint32_t> literalValueBlocks(const Project& p);  // GU.f4: lowersAsLiteral of every block (below)

const Send* storedSend(const Track& t, TrackId ret) {
  for (const Send& s : t.mixer.sends)
    if (s.target == ret) return &s;
  return nullptr;
}

// ---- TX.all-free: the cables (lower.h "The main path"; main_path.h) -------------------------------------------------
// What the lowering reads of a project's wires before anything else: each track's main path (its blocks in signal
// order, then the blocks off it), and the project with every wire that is NOT a link of a main path, its main ports
// (kMainPort) named. The links are realised as the path's own connections (the series the chain was: the same IR), so
// the rest of the lowering sees a project whose wires are exactly the other cables, by name.
struct Flow {
  MainPath path;
  std::vector<DevicePtr> list;  // flowOrder: the path, then the blocks off it
};
struct Cables {
  // SL.3 (lower.h "Replicated groups"; lane_replicate.h): the ids the lowering made for the groups it plays once per
  // stereo lane (`base` then holds the project with them; none: nothing replicated).
  LaneReplicas replicas;
  // AP.2 (lower.h "Note devices"): the note devices dissolved (note_devices.h) — `base` is the project without them (the
  // original itself when it has none), what everything below is made from.
  NoteDissolve notes;
  Project base;
  Project q;  // the project as lowered: its non-link wires, main ports named (shares every subtree with the original)
  std::unordered_map<uint32_t, Flow> flows;  // by track id
  std::unordered_set<uint32_t> offPath;      // top-level blocks off their track's main path (device ids)
  std::vector<std::pair<WireId, TrackId>> links;  // every main-path link and its track (id order)
  // IG.1-2 (pq/document/instrument_groups.h): the voice contexts — the instrument groups —
  // of the project as lowered (its wires as these Cables hold them: main ports named).
  VoiceContexts contexts;
  // RT.2 (lower.h "Audio In"): the Audio In cables (Wire::recordInput), main ports named, in id order. They are not in
  // `q` (nothing but planWires and the audio tracks' sources read them: an Audio In is no block input, no mixer input).
  WireVec audioIns;
  // FD.2 (pq/document/lanes.h; lower.h "Lane cables"): the wires estimated wider than stereo (by wire id; empty without
  // a pack block).
  LaneWidths lanes;
  // BR22.C (wire_depth.h): the declared range of what each Depth cable carries, by wire id — of the project with its main
  // paths (`base`), which says whether it is a pitch; one walk per source.
  std::unordered_map<uint32_t, SourceRange> ranges;
  const Flow* flowOf(const Track& t) const noexcept {
    const auto it = flows.find(t.id.value);
    return it != flows.end() ? &it->second : nullptr;
  }
};

// The main ports of `d` by name, as the lowering wires them: a meta module's chain input and first output, a group's
// `x` / `y`, a device patch's first non-const `in` (what a chain feeds: effectCall) and first `out`. Instruments and racks
// have no named main input.
MainPorts lowerPortsOf(const Device& d, const graph::PatchLibrary* lib, const DeviceLibrary* devices) {
  if (isGroupDevice(d) || isMetaDevice(d) || isPluginDevice(d)) return mainPortsOf(d, devices);
  (void)lib;
  const graph::Patch* callee = builtinBlockPatch(d);  // GU.2: an atom / value block
  if (callee == nullptr) return {};
  MainPorts m;
  for (NodeIndex v = 0; v < callee->nodeCount(); ++v) {
    const graph::Node& n = callee->node(v);
    if (n.kind == graph::NodeKind::Input && m.in.empty() && callee->outputType(v, 0).rate != graph::Rate::Const)
      m.in = callee->nodeName(v);
    else if (n.kind == graph::NodeKind::Output && m.out.empty())
      m.out = callee->nodeName(v);
  }
  return m;
}

// GU.11: `p` with every block inside a switched-off group switched off too (Device::active: "left out of the graph" —
// a group's contents are the group), sharing every track that has none; `p` itself when no group is off. VS.11: so are the
// `channel` blocks in `whole` (LaneWidths::whole, sorted): switched off, a block passes what reaches it.
Project withGroupsOff(const Project& p, std::span<const DeviceId> whole) {
  bool any = !whole.empty();
  forEachTrack(p, [&](const Track& t, const Track*) {
    for (const DevicePtr& d : t.devices) any = any || (isGroupDevice(*d) && !d->active);
  });
  if (!any) return p;
  Project q = p;
  auto passes = [&](DeviceId id) { return std::binary_search(whole.begin(), whole.end(), id); };
  auto fix = [&](const TrackPtr& tp) -> TrackPtr {
    const Track& t = *tp;
    std::vector<DeviceId> off;
    for (const DevicePtr& d : t.devices)
      if (isGroupDevice(*d) && !d->active) off.push_back(d->id);
    if (off.empty() && std::none_of(t.devices.begin(), t.devices.end(), [&](const DevicePtr& d) { return passes(d->id); })) return tp;
    // SW.P5: one indexed walk up each device's groups. A walk of the list per level and per switched-off group was
    // quadratic: ~40 ms per call on a 2k-block project, and cablesOf (which calls this) runs twice on the UI thread
    // per load / structural edit (params, wire states) and three times in the compile worker's lowering.
    std::sort(off.begin(), off.end());
    const DeviceIndex index(t.devices);
    auto inOffGroup = [&](const Device& d) {
      const Device* at = &d;
      for (uint32_t step = 0; at != nullptr && at->group.valid() && step < kMaxGroupDepth; ++step) {
        if (std::binary_search(off.begin(), off.end(), at->group)) return true;
        at = index.find(at->group);
      }
      return false;
    };
    auto nt = std::make_shared<Track>(t);
    for (DevicePtr& d : nt->devices) {
      if (!d->active || !((d->group.valid() && inOffGroup(*d)) || passes(d->id))) continue;
      auto x = std::make_shared<Device>(*d);
      x->active = false;
      d = std::move(x);
    }
    return nt;
  };
  std::function<TrackPtr(const TrackPtr&)> walk = [&](const TrackPtr& tp) -> TrackPtr {
    TrackPtr t = fix(tp);
    if (t->children.empty()) return t;
    auto nt = std::make_shared<Track>(*t);
    for (TrackPtr& ch : nt->children) ch = walk(ch);
    return nt;
  };
  for (TrackPtr& t : q.tracks) t = walk(t);
  for (TrackPtr& t : q.returns) t = walk(t);
  if (q.master) q.master = walk(q.master);
  return q;
}

// RT.1 / RT.2 (pq/document/audio_in.h): `p` without its Audio In cables (Wire::recordInput; a mixer-out start goes
// nowhere else), or none when it has none. The rest of the lowering reads the project without them; cablesOf keeps
// them apart (Cables::audioIns) for planWires and the recording tracks (lower.h "Audio In").
std::optional<Project> withoutAudioIns(const Project& p) {
  const WireList& wl = wiresOf(p);
  if (std::none_of(wl.begin(), wl.end(), [](const Wire& w) { return w.toRecordInput(); })) return std::nullopt;
  WireList rest = wl.without([](const Wire& w) { return w.toRecordInput(); });
  Project q = p;
  q.wires = rest.empty() ? nullptr : std::make_shared<const WireList>(std::move(rest));
  return q;
}

// BR17.K (model.h "Bus nodes"; lower.h "Bus nodes"): `p` with the cables its bus nodes stand for, or none when it has
// none. A Send X node: a cable from its main output into return X's INPUT (Wire::bus: a mixer cable whose target is the
// return's source, summed with the mixers' sends: buildPatch). A Return X node: a cable from return X's own signal (its
// bus sum) into its main input. Each takes the node's id as its wire id (one cable per node; wire and device ids come
// from one IdSource, so no stored wire has it).
std::optional<Project> withBusCables(const Project& p) {
  WireVec made = busCables(p);
  if (made.empty()) return std::nullopt;
  Project q = p;
  q.wires = std::make_shared<const WireList>(wiresOf(p).with(std::move(made)));
  return q;
}

std::shared_ptr<const Cables> cablesOf(const Project& p00, const graph::PatchLibrary* lib, const DeviceLibrary* devices) {
  auto c = std::make_shared<Cables>();
  const std::optional<Project> bussed = withBusCables(p00);  // BR17.K
  const Project& p0 = bussed ? *bussed : p00;
  std::optional<Project> plain = withoutAudioIns(p0);  // RT.2: kept apart below (a copy only when it has one)
  const Project& p = plain ? *plain : p0;
  c->notes = dissolveNoteDevices(p);
  if (c->notes.any) c->base = withoutNoteDevices(p, c->notes);
  else if (plain) c->base = std::move(*plain);
  // SL.3 (lower.h "Replicated groups"): the groups a cable of stereo lanes reaches that are bound to a left / right pair
  // are played once per lane — `base` is then the project with their instances (lane_replicate.h). Not while lane kinds
  // conflict (lower() leaves those cables out and comes here again), and not when the instances cannot be made (the
  // groups are then bound: refused).
  LaneWidths lanes0;
  bool estimated = false;
  {
    const Project& b0 = c->notes.any || plain ? c->base : p;
    if (!wiresOf(b0).empty()) {
      lanes0 = laneWidths(b0);  // FD.2
      estimated = true;
      if (!lanes0.replicated.empty()) {
        Project made;
        if (lanes0.conflicts.empty() && lanes0.refused.empty() && replicateLanes(b0, lanes0, made, c->replicas)) {
          c->base = std::move(made);
          estimated = false;  // (the estimate of the project as lowered: below)
        } else if (lanes0.conflicts.empty() && lanes0.refused.empty()) {
          lanes0 = laneWidths(b0, false);
        }
      }
    }
  }
  if (!(c->notes.any || plain || c->replicas.any())) c->base = p;  // (AQ.11 reads it later: never left empty)
  const Project& b = c->base;  // AP.2: the project as its note devices leave it
  if (!wiresOf(b).empty()) c->lanes = estimated ? std::move(lanes0) : laneWidths(b, false);  // FD.2 (SL.3: of the instances, when there are any)
  c->q = withGroupsOff(b, c->lanes.whole);
  const MainLinks mainLinks(b);  // one pass over the wires for every track's path
  forEachTrack(c->q, [&](const Track& t, const Track*) {  // (q's tracks: GU.11 a switched-off group's blocks are off)
    Flow f;
    f.path = mainPath(t, mainLinks);
    f.list = flowOrder(t, f.path);
    for (const DevicePtr& d : t.devices)
      if (!f.path.contains(d->id)) c->offPath.insert(d->id.value);
    for (const WireId w : f.path.links) c->links.emplace_back(w, t.id);
    c->flows.emplace(t.id.value, std::move(f));
  });
  std::sort(c->links.begin(), c->links.end());
  if (plain)  // RT.2: the Audio In cables, a device's main output named (a frozen or missing source: lowered Inactive)
    for (const Wire& w : wiresOf(p0)) {
      if (!w.toRecordInput()) continue;
      Wire x = w;
      if (x.port.empty() && x.from.valid())
        if (const Device* d = findDevice(b, x.from).device) x.port = lowerPortsOf(*d, lib, devices).out;
      c->audioIns.push_back(std::move(x));
    }
  // BR25.A: an Audio In records one stereo signal: a lane cable into it is merged as into a mixer (lanes.h
  // LaneWidths::merged). Its width: the estimate of the project with these cables.
  if (std::any_of(c->audioIns.begin(), c->audioIns.end(), [](const Wire& w) { return w.from.valid(); })) {
    Project with = b;
    with.wires = std::make_shared<const WireList>(wiresOf(b).with(WireVec(c->audioIns)));
    const LaneWidths lanes = laneWidths(with, false);
    for (const Wire& w : c->audioIns)
      if (const uint16_t n = lanes.mergeOf(w.id); n != 0) c->lanes.merged.emplace_back(w.id, n);
    std::sort(c->lanes.merged.begin(), c->lanes.merged.end());
  }
  const WireList& wires = wiresOf(b);
  if (wires.empty()) return c;
  c->contexts = voiceContexts(b);  // (the original project: its main paths; contexts hold its devices, shared by q)
  const std::vector<Wire> past = notesPastOff(b, wires);  // (as the contexts saw them)
  WireVec rest;
  rest.reserve(wires.size());
  // PF.6: every device by id once (findDevice per device walks the whole project).
  std::unordered_map<uint32_t, const Device*> byId;
  forEachTrack(b, [&](const Track& t, const Track*) {
    for (const DevicePtr& d : t.devices) byId.emplace(d->id.value, d.get());
  });
  std::unordered_map<uint32_t, MainPorts> ports;
  auto portsOf = [&](DeviceId id) -> const MainPorts& {
    auto it = ports.find(id.value);
    if (it == ports.end()) {
      const auto d = id.valid() ? byId.find(id.value) : byId.end();
      it = ports.emplace(id.value, d != byId.end() ? lowerPortsOf(*d->second, lib, devices) : MainPorts{}).first;
    }
    return it->second;
  };
  for (const Wire& w : wires) {
    if (std::binary_search(c->links.begin(), c->links.end(), std::pair<WireId, TrackId>{w.id, TrackId{}},
                           [](const auto& a, const auto& b) { return a.first < b.first; }))
      continue;
    Wire x = pastOff(past, w);
    if (x.port.empty() && !x.fromNoteSource()) x.port = portsOf(x.from).out;
    if (x.param.empty() && !x.toMixer()) x.param = portsOf(x.to).in;
    // BR22.C: a notes cable straight into a group inside an instrument group (across its edge: the track's jack into a
    // Phase Accumulator module in it) is what the instrument's own In would give it: the note, by its input's meaning.
    if (x.fromNoteSource() && x.port.empty() && !x.toMixer())
      if (const VoiceContext* v = c->contexts.memberOf(x.to); v != nullptr && v->source == x.noteSource) {
        const auto d = byId.find(x.to.value);
        if (d != byId.end() && isGroupDevice(*d->second)) {
          x.noteSource = {};
          x.from = v->block->id;
          x.port = std::string(kGroupInPort);
        }
      }
    rest.push_back(std::move(x));
  }
  c->q.wires = rest.empty() ? nullptr : std::make_shared<const WireList>(std::move(rest));
  std::vector<const Wire*> walked;
  for (const Wire& w : wires) {
    if (!w.depth() || w.toMixer()) continue;
    const auto same = std::find_if(walked.begin(), walked.end(), [&](const Wire* x) {
      return x->from == w.from && x->noteSource == w.noteSource && x->mixerOut == w.mixerOut && x->port == w.port;
    });
    if (same != walked.end()) {
      c->ranges.emplace(w.id.value, c->ranges.at((*same)->id.value));
      continue;
    }
    c->ranges.emplace(w.id.value, declaredRange(b, w));
    walked.push_back(&w);
  }
  return c;
}

// AP.2 (lower.h "Note devices"): every note device's runtime params as knob positions (no track patch links them). CP.8: of
// the tracks that play (as `plan`: a switched-off track is left out with its members).
void noteDeviceParams(const Project& p, std::vector<LoweredParam>& out) {
  auto add = [&](const Device& d) {
    const NoteDeviceType* t = noteDeviceTypeOf(d);
    if (t == nullptr) return;
    const std::string dev = std::to_string(d.id.value);
    for (const NoteParamSpec& s : t->params) {
      if (!s.runtime) continue;
      const DeviceValue* v = d.param(s.name);
      const double pos = v != nullptr ? v->value : noteParamPosition(s, s.def);
      out.push_back(LoweredParam{"dev" + dev + ":" + s.name + std::string(kPositionKeySuffix), graph::kNone, s.name,
                                 static_cast<float>(pos), ParamRef::device(d.id, s.name), true});
    }
  };
  auto walk = [&](auto&& self, const std::vector<TrackPtr>& list) -> void {
    for (const TrackPtr& t : list) {
      if (!t->active) continue;
      for (const DevicePtr& d : t->devices) add(*d);
      self(self, t->children);
    }
  };
  walk(walk, p.tracks);
  walk(walk, p.returns);
  if (p.master)
    for (const DevicePtr& d : p.master->devices) add(*d);
}

// SI.4 (lower.h "Voice contexts"): what a member of an instrument group CARRIES out of its main output, read from its
// callee's declarations — nothing per type. Control: the same value in every voice and no state of its own (a value
// block, arithmetic on them): it decides nothing. Single: one signal whatever reaches it — an atom whose output is
// declared global (convolve, widen, crossover, a voice reducer: the compiler sums the voices INTO it) or what is made
// from such a signal: the member runs once. Voice: anything else (a voice.* source, a free-running stateful atom of
// controls — one per voice, phase from note-on —, a call it cannot see into): per note, as before.
enum class Carry : uint8_t { Control, Single, Voice };  // the join is the max
Carry joinCarry(Carry a, Carry b) noexcept { return a < b ? b : a; }
// The carry of `callee`'s first `out` when every `in` carries `in` (a conservative join of the member's inputs: the
// result is never below what per-input carries would give).
Carry calleeCarry(const graph::Patch& callee, Carry in) {
  const graph::NodeIndex n = callee.nodeCount();
  std::vector<Carry> at(n, Carry::Control);
  std::vector<std::vector<graph::NodeIndex>> drivers(n);
  for (const graph::Wire& w : callee.wires()) drivers[w.to.node].push_back(w.from.node);
  auto eval = [&](graph::NodeIndex v) {
    const graph::Node& node = callee.node(v);
    Carry j = Carry::Control;
    for (const graph::NodeIndex d : drivers[v]) j = joinCarry(j, at[d]);
    switch (node.kind) {
      case graph::NodeKind::Input: return in;
      case graph::NodeKind::Const:
      case graph::NodeKind::Param: return Carry::Control;
      case graph::NodeKind::Output:
      case graph::NodeKind::Export: return j;
      case graph::NodeKind::Atom: {
        const graph::AtomSignature& sig = graph::atomSignature(node.atom);
        if (sig.category == graph::AtomCategory::Voice || sig.has(graph::atom_flags::kNeedsVoice)) return Carry::Voice;
        // A declared global output: one signal (the voices reaching it are summed); a global source without inputs
        // (sr, transport.*) is a control.
        if (node.numOutputs > 0 && callee.outputType(v, 0).poly == graph::Poly::Global)
          return !drivers[v].empty() ? Carry::Single : Carry::Control;
        if (sig.has(graph::atom_flags::kStateful) && j == Carry::Control) return Carry::Voice;  // free-running (infer.h)
        return j;
      }
      default: return Carry::Voice;  // a call, an equation: not looked into
    }
  };
  // Iterated to a fixpoint (callees are small; one that does not settle counts as per voice).
  bool changed = true;
  for (uint32_t pass = 0; changed && pass < n + 2; ++pass) {
    changed = false;
    for (graph::NodeIndex v = 0; v < n; ++v)
      if (const Carry c = eval(v); c != at[v]) {
        at[v] = c;
        changed = true;
      }
  }
  if (changed) return Carry::Voice;
  for (graph::NodeIndex v = 0; v < n; ++v)
    if (callee.node(v).kind == graph::NodeKind::Output) return at[v];
  return Carry::Control;
}

struct Callees {
  const graph::PatchLibrary* lib = nullptr;  // the library, or the combined one (LoweredProject::userLibrary)
  std::shared_ptr<const Cables> cables;      // TX.all-free: the main paths (never null once made)
  bool isOffPath(const Device& d) const noexcept { return cables != nullptr && cables->offPath.count(d.id.value) != 0; }
  // IG.1-2 (lower.h "Voice contexts"): the MIDI tracks whose notes something plays or reads — a voice context's source,
  // or a block outside every context that reads the newest note (a notes cable into a meta module's input, a note output
  // wire, a meta module heading the path) — and so play voices.
  std::unordered_set<uint32_t> voicedTracks;
  // IG.1-2: the voice contexts (Cables::contexts) and, per context, which of its members run per note (the rest run
  // once: only single-signal cables reach them from inside; SPEC §15 2026-11-06), by device id.
  const VoiceContexts* contexts = nullptr;
  std::unordered_set<uint32_t> perNote;
  const VoiceContext* contextOf(DeviceId d) const noexcept { return contexts != nullptr ? contexts->of(d) : nullptr; }
  const VoiceContext* blockContext(DeviceId d) const noexcept { return contexts != nullptr ? contexts->blockOf(d) : nullptr; }
  // A member of an instrument group (inside it: per note or once), not the block itself.
  const VoiceContext* memberContext(DeviceId d) const noexcept { return contexts != nullptr ? contexts->memberOf(d) : nullptr; }
  bool runsPerNote(DeviceId d) const noexcept { return perNote.count(d.value) != 0; }
  // SI.4: the nested groups of an instrument group whose main output gives ONE signal (their Out terminal is fed only
  // by members that run once): a cable from it is single-signal while the group itself runs per note.
  std::unordered_set<uint32_t> singleOut;
  bool givesSingle(DeviceId d) const noexcept { return singleOut.count(d.value) != 0; }
  // SI.4: the members that carry a control (Carry::Control: the same value in every voice; they run per note).
  std::unordered_set<uint32_t> controls;
  std::unordered_map<uint32_t, const graph::Patch*> userRoot;  // device id → its own root (null: nothing plays)
  // TMM.10-fix1: each active chain meta device's stage (what reaches its chain input: metaStages).
  std::unordered_map<uint32_t, ChainStage> metaStage;
  // TX.patching / IG.1-2: the meta devices expanded in a voice context (MetaExpander::chainDevice): an instrument
  // group's members.
  std::unordered_set<uint32_t> freeVoiced;
  // TX.groups-fix1: the switched-off free devices that pass their chain input to their main output (lower.h "Free
  // devices"): device id → its pass-through patch (in MetaPatches).
  std::unordered_map<uint32_t, const graph::Patch*> bypass;
  const ChainStage* stageOf(const Device& d) const noexcept {
    const auto it = metaStage.find(d.id.value);
    return it != metaStage.end() ? &it->second : nullptr;
  }
  // Whether chain meta device (TX.groups-fix1: or group) `d` takes the note source (its chain input is wired to it: it
  // starts the voices).
  bool readsNotes(const Device& d) const noexcept {
    const ChainStage* s = stageOf(d);
    return s != nullptr && s->in == ChainSignal::Notes;
  }
  // TX.groups-fix1 / IG.1-2: what a group plays — an instrument group GroupNotes (its In the notes per voice, its Out
  // per voice: the context sums it, lower.h "Voice contexts"), any other Group.
  // GU.2: a group nested inside an instrument group that runs per note passes its signals per voice (GroupVoice).
  const graph::Patch& groupCallee(const Device& d) const noexcept {
    if (blockContext(d.id) != nullptr) return groupNotesPatch();
    // FD.2 (lanes.h LaneWidths::bound): a cable its inside cannot take reaches it: its main input bound, so the compiler
    // refuses that cable.
    const uint16_t in = cables != nullptr ? cables->lanes.boundOf(d.id) : uint16_t{0};
    if (memberContext(d.id) != nullptr && runsPerNote(d.id)) return in != 0 ? groupInWidthPatch(in, true) : groupVoicePatch();
    return in != 0 ? groupInWidthPatch(in, false) : groupPatch();
  }
  const graph::Patch* find(const Device& d) const noexcept {
    if (lib == nullptr) return nullptr;
    if (const auto it = userRoot.find(d.id.value); it != userRoot.end()) return it->second;
    if (isGroupDevice(d)) return &groupCallee(d);  // TX.groups (lower.h "Groups"; the graph's library holds it)
    if (isMetaDevice(d)) return nullptr;
    if (isAtomDevice(d)) {  // GU.2 (lower.h "Atom and value blocks")
      // GU.9: a voice terminal outside a voice reads 0 (its stand-in has the same outputs).
      if (const graph::Patch* v = voicelessAtomPatch(atomDeviceName(d)); v != nullptr && !runsPerNote(d.id)) return v;
      return atomBlockPatch(atomDeviceName(d));
    }
    if (isValueDevice(d)) return &valuePatch();
    if (isBusDevice(d)) return busPatch(isBusSendDevice(d));  // BR17.K
    return nullptr;  // GU.11: not a block
  }
};

// TMM.10-fix1: the stage of every active chain meta device of `p` (pq/document/meta.h chainStages; lower.h "Meta
// modules"): a track's own list starts at the note source (a MIDI track) or at audio; a rack chain at the note source
// (an Instrument Rack) or at audio, its later stages global (`voices` false: a rack chain's lowering sums nothing per
// voice between its devices — the pre-fix1 rule, QUESTIONS Q?-TMM.10-fix1-a item 5).
std::unordered_map<uint32_t, ChainStage> metaStages(const Project& p, const Cables& cables) {
  std::unordered_map<uint32_t, ChainStage> out;
  struct Work {
    const std::vector<DevicePtr>* list;
    bool notes, voices;
    const MainPath* path;
  };
  std::vector<Work> work;
  forEachTrack(p, [&](const Track& t, const Track*) {
    // TX.all-free: a track's blocks in flow order along its main path (the blocks off it take no part in the flow).
    const Flow* f = cables.flowOf(t);
    work.push_back(Work{f != nullptr ? &f->list : &t.devices, t.kind == TrackKind::Midi, true, f != nullptr ? &f->path : nullptr});
    while (!work.empty()) {
      const Work w = work.back();
      work.pop_back();
      for (const ChainStage& s : chainStages(p, *w.list, w.notes, w.voices, w.path))
        if (isMetaDevice(*s.device) || isGroupDevice(*s.device)) out.emplace(s.device->id.value, s);  // TX.groups-fix1
    }
  });
  return out;
}

// The callees of `p`'s blocks: `base`, plus (with `combined`: what a graph needs — lower(), the wire planner's walk into
// callees) a combined library holding the native engines' expansions and the block patches `base` lacks; without it
// (the param fast path: only roots are looked at) nothing is built but the per-device lookup.
struct UserCallees {
  Callees callees;
  std::shared_ptr<graph::PatchLibrary> combined;
  std::vector<LoweredProject::DeviceError> errors;
  std::shared_ptr<MetaPatches> meta;                       // TMM.3: the expansions (combined only)
  std::vector<LoweredProject::MetaResource> metaResources;  // TMM.3 (combined only)
};

using MetaSlotOf = std::function<uint32_t(DeviceId, std::string_view, uint32_t)>;
// VP.4: the plugin slots and live latencies (LowerOptions::pluginSlotOf / pluginLatencyOf).
struct PluginLower {
  const std::function<uint32_t(DeviceId)>* slotOf = nullptr;
  const std::function<uint32_t(DeviceId)>* latencyOf = nullptr;
};


bool addsAfterLaw(const Wire& w, const Device& d);  // TX.knob-curves (below)

// PF.6: a project's wires by target device id (a mixer wire under its `to` as well; users filter).
using WiresTo = WiresByTarget;  // (wire_depth.h)
WiresTo wiresByTarget(const Project& p) {
  WiresTo out;
  out.reserve(wiresOf(p).size());
  for (const Wire& w : wiresOf(p)) out[w.to.value].push_back(&w);
  return out;
}

// TMM.3: expanding a project's meta modules (lower.h "Meta modules").
class MetaExpander {
public:
  // PF.6: `wiresTo`: the project's wires by target device id (makeCallees: built once, not scanned per device / param).
  MetaExpander(const Project& p, UserCallees& u, const MetaSlotOf* slotOf, const WiresTo& wiresTo)
      : p_(p), u_(u), slotOf_(slotOf), wiresTo_(wiresTo) {}

  MetaPatches& patches() {
    if (!u_.meta) {
      u_.meta = std::make_shared<MetaPatches>();
      u_.meta->prelude = meta::prelude();
    }
    return *u_.meta;
  }

  // A chain meta device's expansion, its form from what reaches its chain input (TMM.10-fix1: `stage`, pq/document/
  // meta.h chainStages; never from its type or kind), or null when its type is unknown. TX.patching: a FREE device
  // (out of the series) plays its Nested form — every input an `in` with its default, outputs of any poly — in the
  // track's voice context when the track plays voices (`voiced`), so polyphony follows its wires: the compiler runs it
  // per voice exactly when a per-voice signal reaches it or its output feeds voice processing (pq/graph/infer.h).
  const graph::Patch* chainDevice(const Device& d, const Track& t, const ChainStage& stage, bool voiced = false) {
    const meta::Type* type = meta::findType(metaDeviceType(d));
    if (type == nullptr) return nullptr;
    const std::vector<double> settings = metaSettings(d, "", *type);
    std::vector<uint8_t> modulated(type->params.size(), 0);
    for (size_t i = 0; i < type->params.size(); ++i) modulated[i] = modulatedParam(d, t, type->params[i].name) ? 1 : 0;
    meta::ExpandContext c;
    // IG.1-2: on a main path a meta module is outside every instrument group: single-signal (ChainAudio, global) —
    // what reaches its chain input is audio, or at a MIDI track's note source the newest note (buildPatch). No voice runs.
    c.form = meta::Form::ChainAudio;
    c.voice = false;
    c.chainInput = stage.input;
    if (u_.callees.isOffPath(d)) {  // TX.all-free: off the main path
      c.form = meta::Form::Nested;
      c.voice = voiced;
      c.chainInput = meta::kTypeChainInput;
    }
    // TX.patching: the inputs wires reach become `in`s of the expansion (model.h "Modulation wires": every cable into
    // an input adds raw, MD.1: whatever its law).
    std::vector<uint8_t> wired(type->inputs.size(), 0);
    bool anyWired = false;
    for (const Wire* wp : into(d.id))
      if (const int32_t i = type->inputIndex(wp->param); i >= 0 && type->inputs[static_cast<size_t>(i)].kind == graph::Kind::Real) {
        wired[static_cast<size_t>(i)] = 1;
        anyWired = true;
      }
    if (anyWired) c.wired = wired;
    if (type->sweep != nullptr) {  // AQ.11: what drives them, read off the stored cables (its main paths' links too)
      const Project& stored = u_.callees.cables != nullptr ? u_.callees.cables->base : p_;
      if (!storedInto_) storedInto_ = wiresByTarget(stored);
      sweepParams(stored, d, *type, wired, modulated, &*storedInto_);
    }
    return expandInstance(d, t, "", *type, c, settings, modulated);
  }

private:
  // Whether a chain device's param is not static: an automation lane or a modulation wire drives it.
  bool modulatedParam(const Device& d, const Track& t, std::string_view name) {
    const ParamRef ref = ParamRef::device(d.id, name);
    for (const LanePtr& l : t.lanes)
      if (l->param == ref) return true;
    for (const Wire* w : into(d.id))
      if (w->param == name) return true;
    return false;
  }
  std::span<const Wire* const> into(DeviceId d) const noexcept {
    const auto it = wiresTo_.find(d.value);
    return it != wiresTo_.end() ? std::span<const Wire* const>(it->second) : std::span<const Wire* const>();
  }

  const graph::Patch* expandInstance(const Device& d, const Track& t, const std::string& path, const meta::Type& type,
                                     meta::ExpandContext c, const std::vector<double>& settings,
                                     const std::vector<uint8_t>& modulated) {
    c.settings = settings;
    c.modulated = modulated;
    c.loopOversample = p_.loopOversample;  // OS.1
    // The slots of the resources these settings read (the link owns them; LowerOptions::metaSlotOf).
    std::vector<double> resolved = settings;
    for (size_t i = 0; i < type.settings.size(); ++i)
      resolved[i] = std::clamp(resolved[i], std::min(type.settings[i].min, type.settings[i].max),
                               std::max(type.settings[i].min, type.settings[i].max));
    const std::vector<meta::ResourceRequest> requests =
        type.resources != nullptr ? type.resources(resolved, modulated) : std::vector<meta::ResourceRequest>{};
    std::vector<uint32_t> slots;
    // TMM.8-fix: the table's structural variant rides in the index's upper bits (meta::Type::tableVariant).
    const uint32_t variant = type.tableVariant != nullptr ? type.tableVariant(resolved, modulated) & 0xFFFFu : 0u;
    // SL.3 (lower.h "Replicated groups"): an engine of lane instance k ≥ 1 is the document's engine `owner` once more —
    // the same data, a slot of its own (asked for as index | k << 8: its own state, tap or history; what can be shared
    // between the instances' slots is the link's to share).
    const LaneReplicas* reps = u_.callees.cables != nullptr && u_.callees.cables->replicas.any() ? &u_.callees.cables->replicas : nullptr;
    const uint32_t instance = reps != nullptr ? reps->lane(d.id.value) : 0u;
    const DeviceId owner{reps != nullptr ? reps->original(d.id.value) : d.id.value};
    for (const meta::ResourceRequest& r : requests) {
      if (slots.size() <= r.index) slots.resize(r.index + 1, 0);
      slots[r.index] = slotOf_ != nullptr && *slotOf_ ? (*slotOf_)(owner, path, r.index | (instance << 8) | (variant << 16)) : 0;
    }
    c.slots = slots;
    const uint64_t key = meta::expansionKey(type, c);
    auto e = meta::expand(type, c, meta::instanceName(type, d.id.value, path, key));
    if (!e) {
      u_.errors.push_back({owner, e.error().message, false});
      return nullptr;
    }
    const MetaInstance* inst = d.metaAt(path);
    for (const meta::ResourceRequest& r : e->resources) {
      LoweredProject::MetaResource m;
      m.track = t.id;
      m.device = owner;
      m.instance = instance;
      m.path = path;
      m.type = std::string(type.id);
      m.request = r;
      m.slot = r.index < slots.size() ? slots[r.index] : 0;
      // SL.5 (lanes.h "Lane data"): lane `instance`'s record of the N the engine is replicated over (none: All's).
      m.lanes = reps != nullptr ? reps->lanes(d.id.value) : 0u;
      m.data = metaLaneData(type, inst, instance, m.lanes);
      m.modulated = modulated;
      u_.metaResources.push_back(std::move(m));
    }
    return &patches().patches.emplace_back(std::move(e->patch));
  }

  const Project& p_;
  UserCallees& u_;
  const MetaSlotOf* slotOf_;
  const WiresTo& wiresTo_;
  std::optional<WiresTo> storedInto_;  // AQ.11: of Cables::base, made at the first device that asks
};

// TX.all-free: `p` is the project as lowered (Cables::q), `cables` its main paths.
UserCallees makeCallees(const Project& p, std::shared_ptr<const Cables> cables, const graph::PatchLibrary* base,
                        bool combined, const MetaSlotOf* metaSlotOf = nullptr, PluginLower plugins = {}) {
  UserCallees u;
  u.callees.lib = base;
  u.callees.cables = cables;  // (read again below)
  if (base == nullptr) return u;
  // TMM.3: meta modules — the native engines.
  const WiresTo wiresTo = wiresByTarget(p);  // PF.6
  MetaExpander ex(p, u, metaSlotOf, wiresTo);
  std::shared_ptr<const meta::Prelude> prelude;
  bool staged = false;  // TMM.10-fix1: every chain meta device's stage, computed at the first one met
  // TX.groups-fix1: a group's stage decides what it plays (Callees::groupCallee) and whether it takes the notes.
  bool groups = false;
  forEachDevice(p, [&](const Device& d, const Track&) { groups = groups || isGroupDevice(d); });
  if (groups) {
    staged = true;
    u.callees.metaStage = metaStages(p, *u.callees.cables);
  }
  // IG.1-2 (lower.h "Voice contexts"): the voice contexts, which of their members run per note, and the MIDI tracks
  // whose notes something plays or reads (Callees::voicedTracks).
  u.callees.contexts = &u.callees.cables->contexts;
  if (!staged) {  // (a rack chain may start with a meta module, a path with a meta module reading the notes)
    staged = true;
    u.callees.metaStage = metaStages(p, *u.callees.cables);
  }
  for (const VoiceContext& c : u.callees.contexts->list) {
    if (!c.block->active) continue;
    u.callees.voicedTracks.insert(c.source.value);
    // A member runs ONCE when what it carries out (Carry: its callee's declarations and what reaches it from inside the
    // group) is a single signal: the inputs from inside that decide are single-signal — a cable marked single, or one
    // from a member that runs once — or its callee makes one signal of whatever reaches it (SI.4: a declared global
    // output, as the Imager EQ's convolve). Controls (value blocks, arithmetic on them) and inputs from outside are
    // broadcast and decide nothing. Every other member runs per note.
    // GU.2: its members at any depth (a nested group is a member that runs per note because its parent does). SI.4: a
    // nested group carries two signals — what its In terminal gives inside (what reaches it) and what its main output
    // gives outside (what reaches its Out terminal from its members): a per-note group whose Out is fed one signal
    // gives one signal (Callees::singleOut).
    const std::vector<const Device*> members = groupMembersDeep(c.home->devices, c.block->id);
    std::unordered_map<uint32_t, Carry> carry, outCarry;
    std::unordered_map<uint32_t, const graph::Patch*> calleeOf;
    std::shared_ptr<const meta::Prelude> pre;
    for (const Device* m : members) {
      carry[m->id.value] = Carry::Control;
      const graph::Patch* q = nullptr;
      if (isAtomDevice(*m)) {
        q = atomBlockPatch(atomDeviceName(*m));
      } else if (isValueDevice(*m)) {
        q = &valuePatch();
      } else if (isMetaDevice(*m)) {  // (its type's default expansion: what its atoms declare)
        if (!pre) pre = meta::prelude();
        if (const meta::Prelude::Entry* e = pre->find(metaDeviceType(*m))) q = &e->nested;
      }
      calleeOf[m->id.value] = q;
      if (isGroupDevice(*m)) outCarry[m->id.value] = Carry::Control;
    }
    auto inside = [&](const Wire& w) {
      if (w.fromNoteSource()) return w.noteSource == c.source;
      if (w.from == c.block->id) return w.port == kGroupInPort;
      return carry.count(w.from.value) != 0;
    };
    auto carried = [&](const Wire& w) {  // what an inside wire brings
      if (w.fromNoteSource() || w.from == c.block->id) return w.single ? Carry::Single : Carry::Voice;
      const auto o = outCarry.find(w.from.value);
      const Carry from = o != outCarry.end() && w.port != kGroupInPort ? o->second : carry.at(w.from.value);
      return w.single && from == Carry::Voice ? Carry::Single : from;
    };
    bool changed = true;
    for (size_t pass = 0; changed && pass < 4 * members.size() + 8; ++pass) {
      changed = false;
      for (const Device* m : members) {
        Carry in = Carry::Control, out = Carry::Control;
        if (const auto wi = wiresTo.find(m->id.value); wi != wiresTo.end())
          for (const Wire* wp : wi->second) {  // PF.6: its own inputs only
            const Wire& w = *wp;
            if (w.toMixer() || !inside(w)) continue;
            // GU.9: a nested group's Out terminal is fed by its own members (what it gives, not what it takes).
            if (w.param == kGroupOutPort && isGroupDevice(*m)) out = joinCarry(out, carried(w));
            else in = joinCarry(in, carried(w));
          }
        const graph::Patch* q = calleeOf.at(m->id.value);
        const Carry now = isGroupDevice(*m) ? in : q != nullptr ? calleeCarry(*q, in) : Carry::Voice;
        if (now != carry[m->id.value]) {
          carry[m->id.value] = now;
          changed = true;
        }
        if (isGroupDevice(*m) && out != outCarry[m->id.value]) {
          outCarry[m->id.value] = out;
          changed = true;
        }
      }
    }
    for (const Device* m : members) {  // (a fixpoint that does not settle: everything per note, as before)
      if (changed || carry.at(m->id.value) != Carry::Single) u.callees.perNote.insert(m->id.value);
      if (!changed && isGroupDevice(*m) && outCarry.at(m->id.value) == Carry::Single) u.callees.singleOut.insert(m->id.value);
      if (!changed && carry.at(m->id.value) == Carry::Control) u.callees.controls.insert(m->id.value);
    }
  }
  // Readers of the newest note outside every context: a notes cable into a meta module's input, a note output wire,
  // a meta module that heads a MIDI track's path and takes the notes.
  for (const Wire& w : wiresOf(p))
    if (w.fromNoteSource() && !w.toMixer())
      if (const Track* src = findTrackPtr(p, w.noteSource); src != nullptr && src->kind == TrackKind::Midi) {
        if (!w.port.empty()) {
          u.callees.voicedTracks.insert(src->id.value);
          continue;
        }
        if (const DeviceLoc l = findDevice(p, w.to); l.device != nullptr && isMetaDevice(*l.device))
          u.callees.voicedTracks.insert(src->id.value);
      }
  forEachTrack(p, [&](const Track& t, const Track*) {
    if (t.kind != TrackKind::Midi) return;
    if (const Flow* f = u.callees.cables->flowOf(t))
      for (const Device* x : f->path.blocks) {
        if (!x->active) continue;
        if (isMetaDevice(*x) && u.callees.readsNotes(*x)) u.callees.voicedTracks.insert(t.id.value);
        break;
      }
  });
  forEachDevice(p, [&](const Device& d, const Track& t) {
    if (isPluginDevice(d)) {  // VP.4 (lower.h "Plugins"): its own patch, the exposed params only (both paths alike)
      const uint32_t slot = plugins.slotOf != nullptr && *plugins.slotOf ? (*plugins.slotOf)(d.id) : kNoPluginSlot;
      const uint32_t lat = plugins.latencyOf != nullptr && *plugins.latencyOf ? (*plugins.latencyOf)(d.id)
                           : d.plugin                                         ? d.plugin->latency
                                                                              : 0u;
      if (!u.meta) {
        u.meta = std::make_shared<MetaPatches>();
        u.meta->prelude = meta::prelude();
      }
      u.callees.userRoot[d.id.value] =
          &u.meta->patches.emplace_back(pluginCalleePatch(d, exposedPluginParams(p, t, d), slot, lat));
      return;
    }
    if (isMetaDevice(d)) {
      if (!staged) {
        staged = true;
        u.callees.metaStage = metaStages(p, *u.callees.cables);
      }
      // An inactive device has no stage (it is not lowered); its kind stands in (its form for a lookup only).
      const auto sit = u.callees.metaStage.find(d.id.value);
      ChainStage st;
      if (sit != u.callees.metaStage.end()) {
        st = sit->second;
      } else {
        st.device = &d;
        const meta::Type* type = meta::findType(metaDeviceType(d));
        st.input = type != nullptr ? metaChainInput(d, *type) : -1;
        st.in = st.input < 0 ? ChainSignal::None : d.kind == DeviceKind::Instrument ? ChainSignal::Notes : ChainSignal::Audio;
      }
      if (combined) {
        // IG.1-2: a meta device inside an instrument group that runs per note plays in its source's voice context
        // (its Nested form: per voice where the voices reach it, pq/graph/infer.h); everywhere else it is single-signal.
        const bool voiced = u.callees.memberContext(d.id) != nullptr && u.callees.runsPerNote(d.id);
        if (voiced) u.callees.freeVoiced.insert(d.id.value);
        u.callees.userRoot[d.id.value] = ex.chainDevice(d, t, st, voiced);
        return;
      }
      // The param fast path reads only the root's params: the prelude's form of the type has the same ones (the
      // form of the stage, so the lowering's instrument check agrees).
      if (!prelude) prelude = meta::prelude();
      const meta::Prelude::Entry* e = prelude->find(metaDeviceType(d));
      const meta::Form f = meta::Form::ChainAudio;  // IG.1-2
      const std::optional<graph::Patch>* form = e == nullptr                   ? nullptr
                                                : f == meta::Form::ChainNotes ? &e->notes
                                                : f == meta::Form::ChainVoice ? &e->voice
                                                                              : &e->audio;
      u.callees.userRoot[d.id.value] = form != nullptr && *form ? &**form : nullptr;
      return;
    }
  });
  // TX.groups-fix1 (lower.h "Free devices"): a switched-off free device whose main output a wire reads passes what
  // reaches its chain input (the input a chain would feed: a meta module's chain input, else the first non-const `in`)
  // to that output, as the chain passes a switched-off device by: a call of `pass__<in>__<out>` (one `in`, one `out`,
  // any poly, up to stereo; nothing else).
  if (combined && !wiresOf(p).empty()) {
    std::unordered_map<std::string, const graph::Patch*> made;
    forEachDevice(p, [&](const Device& d, const Track& t) {
      // (GU.11: a switched-off GROUP too — its x → y, what reaches it passes on, as a switched-off device's did.)
      if (d.active || !u.callees.isOffPath(d)) return;
      // An instrument that notes reach (a rack's second chain) takes them with it: their Hz is no signal for what is behind
      // it (instrument_groups.h "BEHIND A SWITCHED-OFF INSTRUMENT"; another instrument there has its own notes cable).
      const WireList& ws = wiresOf(p);
      if (keepsNotes(p, t, d) && std::any_of(ws.begin(), ws.end(), [&](const Wire& w) {
            const Track* from = w.fromNoteSource() && w.port.empty() && w.to == d.id && (w.param.empty() || w.param == "x") ? findTrackPtr(p, w.noteSource) : nullptr;
            return from != nullptr && from->kind == TrackKind::Midi;
          }))
        return;
      // BP.1: a block inside a switched-off group is left out with it (withGroupsOff), never a pass of its own: the
      // group's other outputs (a Multiband Split's band jacks) give the inactive default.
      {
        DeviceId g = d.group;
        for (uint32_t depth = 0; g.valid() && depth <= kMaxGroupDepth; ++depth) {
          const auto it = std::find_if(t.devices.begin(), t.devices.end(), [&](const DevicePtr& x) { return x->id == g; });
          if (it == t.devices.end()) break;
          if (!(*it)->active) return;
          g = (*it)->group;
        }
      }
      std::string in, out;
      if (isMetaDevice(d)) {
        const meta::Type* type = meta::findType(metaDeviceType(d));
        if (type == nullptr || type->outputs.empty()) return;
        if (const int32_t i = metaChainInput(d, *type); i >= 0) in = std::string(type->inputs[static_cast<size_t>(i)].name);
        out = std::string(type->outputs.front().name);
      } else if (const graph::Patch* root = u.callees.find(d)) {
        for (NodeIndex v = 0; v < root->nodeCount(); ++v) {
          const graph::Node& n = root->node(v);
          if (n.kind == graph::NodeKind::Input && in.empty() && root->outputType(v, 0).rate != graph::Rate::Const)
            in = root->nodeName(v);
          else if (n.kind == graph::NodeKind::Output && out.empty())
            out = root->nodeName(v);
        }
      }
      if (in.empty() || out.empty()) return;
      // BP.1: only where its main input takes what its main output gives (an oscillator, an envelope: their default).
      // (VS.11: a `channel` pick that gives its whole lane cable was switched off for exactly that: withGroupsOff.)
      const std::vector<DeviceId>& whole = u.callees.cables->lanes.whole;
      if (!std::binary_search(whole.begin(), whole.end(), d.id) &&
          !mainInputPasses(p, d, isMetaDevice(d) ? nullptr : u.callees.find(d)))
        return;
      const bool read = std::any_of(wiresOf(p).begin(), wiresOf(p).end(),
                                    [&](const Wire& w) { return w.from == d.id && w.port == out && !w.fromNoteSource(); });
      if (!read) return;
      const std::string name = "pass__" + in + "__" + out;
      auto it = made.find(name);
      if (it == made.end()) {
        if (!u.meta) {
          u.meta = std::make_shared<MetaPatches>();
          u.meta->prelude = meta::prelude();
        }
        // (FD.2: any width — a switched-off block on a lane cable passes every lane.)
        constexpr graph::PortType kPass = graph::portType(graph::Kind::Real, graph::Rate::Audio, graph::Poly::Infer,
                                                          graph::kWidthInfer);
        graph::Patch bp(name);
        const NodeIndex i = bp.addInput(in, kPass);
        const NodeIndex o = bp.addOutput(out, kPass);
        bp.connect(PortRef{i, 0}, PortRef{o, 0});
        const graph::NodeId passIds[] = {graph::NodeId{1}, graph::NodeId{2}};
        if (!bp.setNodeIds(passIds) || !bp.validate()) return;
        it = made.emplace(name, &u.meta->patches.emplace_back(std::move(bp))).first;
      }
      u.callees.bypass[d.id.value] = it->second;
    });
  }
  if (combined && u.meta) {  // the expansions (and the prelude, for unnamed calls) join the callee library
    if (!u.combined) {
      u.combined = std::make_shared<graph::PatchLibrary>();
      u.combined->addAll(*base);
    }
    for (const graph::Patch& x : u.meta->patches) u.combined->add(x);
    for (const meta::Prelude::Entry& e : u.meta->prelude->entries) u.combined->add(e.nested);
    u.callees.lib = u.combined.get();
  }
  // TX.groups: the group patch joins the callee library when a group plays (the graph calls it by name); TX.groups-fix1:
  // and each variant a group's stage selects.
  // (A DeviceLibrary's own library holds them already: devices.cpp.)
  const bool baseHasGroups = base->find(groupNotesPatch().name()) == &groupNotesPatch() &&
                             base->find(groupPatch().name()) == &groupPatch();
  if (combined && groups && (!baseHasGroups || u.combined)) {
    if (!u.combined) {
      u.combined = std::make_shared<graph::PatchLibrary>();
      u.combined->addAll(*base);
    }
    bool voice = false, notes = false;
    forEachDevice(p, [&](const Device& d, const Track&) {
      if (!isGroupDevice(d)) return;
      const graph::Patch& c = u.callees.groupCallee(d);
      voice = voice || &c == &groupVoicePatch();
      notes = notes || &c == &groupNotesPatch();
    });
    u.combined->add(groupPatch());
    if (voice) u.combined->add(groupVoicePatch());
    if (notes) u.combined->add(groupNotesPatch());
    u.callees.lib = u.combined.get();
  }
  // FD.2: the input-bound group variants in use (lanes.h LaneWidths::bound) and (BR25.A) the merges of the cables that
  // have one, when the base lacks them (a DeviceLibrary holds the usual ones).
  if (combined && cables != nullptr && !cables->lanes.empty()) {
    std::vector<const graph::Patch*> want;
    if (groups && !cables->lanes.bound.empty())
      forEachDevice(p, [&](const Device& d, const Track&) {
        if (!isGroupDevice(d) || cables->lanes.boundOf(d.id) == 0) return;
        const graph::Patch& c = u.callees.groupCallee(d);
        if (std::find(want.begin(), want.end(), &c) == want.end()) want.push_back(&c);
      });
    auto merge = [&](uint16_t width) {
      const graph::Patch* c = &laneMergePatch(width);
      if (std::find(want.begin(), want.end(), c) == want.end()) want.push_back(c);
    };
    for (const auto& [w, width] : cables->lanes.merged) merge(width);
    for (const auto& [g, width] : cables->lanes.narrowed) merge(width);
    for (const graph::Patch* c : want) {
      if ((u.combined ? u.combined.get() : base)->find(c->name()) == c) continue;
      if (!u.combined) {
        u.combined = std::make_shared<graph::PatchLibrary>();
        u.combined->addAll(*base);
      }
      u.combined->add(*c);
      u.callees.lib = u.combined.get();
    }
  }
  // GU.2: atom and value blocks' patches join the callee library when the base lacks them (a DeviceLibrary holds them
  // all: no copy then).
  if (combined) {
    std::vector<const graph::Patch*> blocks;
    forEachDevice(p, [&](const Device& d, const Track&) {
      if (!isAtomDevice(d) && !isValueDevice(d)) return;
      const graph::Patch* bp = builtinBlockPatch(d);
      if (bp != nullptr && u.callees.lib->find(bp->name()) != bp && std::find(blocks.begin(), blocks.end(), bp) == blocks.end())
        blocks.push_back(bp);
      if (isAtomDevice(d))  // GU.9: a voice terminal's stand-in
        if (const graph::Patch* vp = voicelessAtomPatch(atomDeviceName(d));
            vp != nullptr && u.callees.lib->find(vp->name()) != vp && std::find(blocks.begin(), blocks.end(), vp) == blocks.end())
          blocks.push_back(vp);
    });
    if (!blocks.empty()) {
      if (!u.combined) {
        u.combined = std::make_shared<graph::PatchLibrary>();
        u.combined->addAll(*base);
      }
      for (const graph::Patch* bp : blocks) u.combined->add(*bp);
      u.callees.lib = u.combined.get();
    }
  }
  return u;
}

// T4.1: whether a MIDI track lowers an instrument (its first active device, found in the library as one).
bool lowersInstrument(const Track& t, const Callees* lib) noexcept;

// The lowered nodes of a project (active tracks), in forEachTrack order: main tree depth-first, returns, master;
// their routing and their sends. `tableOf` (optional): MIDI tracks following a tuning signal get a tuning node with
// that table (only those that lower an instrument with `lib`: the node feeds its voices).
Plan plan(const Project& p, const TableOf* tableOf, const Callees* lib) {
  Plan pl;
  struct Walk {
    const Project& p;
    std::vector<Node>& nodes;
    const TableOf* tableOf;
    const Callees* lib;
    void operator()(const std::vector<TrackPtr>& list, const Track* parent, TrackPath path) {
      for (uint32_t i = 0; i < list.size(); ++i) {
        const TrackPtr& t = list[i];
        if (!t->active) continue;  // deactivated: left out with its members (Q15)
        if (t->kind != TrackKind::Midi && t->kind != TrackKind::Group && t->kind != TrackKind::Audio) continue;
        TrackPath here = path;
        if (here.depth < kMaxTrackDepth) here.index[here.depth++] = i;
        Node n;
        n.track = t.get();
        n.kind = t->kind == TrackKind::Midi ? Kind::Midi : t->kind == TrackKind::Audio ? Kind::Audio : Kind::Group;
        n.parent = parent;
        if (n.kind == Kind::Midi && tableOf != nullptr && *tableOf && here.depth > path.depth &&
            lib != nullptr && lib->voicedTracks.count(t->id.value) != 0)  // IG.1-2: its notes play somewhere
          for (const TuningId id : trackTuningSignals(p, here)) {
            const TuningSlot* slot = findTuning(p, id);
            n.tunings.push_back(TuningNode{id, &slot->def, (*tableOf)(id, slot->def)});
          }
        nodes.push_back(std::move(n));
        if (t->kind == TrackKind::Group) (*this)(t->children, t.get(), here);
      }
    }
  } walk{p, pl.nodes, tableOf, lib};
  walk(p.tracks, nullptr, TrackPath{});
  // GU.1: every device param with an automation lane (any track: a lane lives on the track holding its device).
  forEachTrack(p, [&](const Track& t, const Track*) {
    for (const LanePtr& l : t.lanes) {
      if (l->param.kind != ParamKind::DeviceParam || l->paramName.empty()) continue;
      auto& list = pl.laned[l->param.owner];
      auto it = std::find_if(list.begin(), list.end(), [&](const auto& e) { return e.first == l->paramName; });
      if (it == list.end()) list.emplace_back(l->paramName, l->id.value);
      else it->second = std::min(it->second, l->id.value);
    }
  });
  if (lib != nullptr) pl.literal = literalValueBlocks(p);  // GU.f4 (lower.h "Structural value blocks")
  const auto mainCount = static_cast<uint32_t>(pl.nodes.size());
  for (const TrackPtr& r : p.returns)
    if (r->active) pl.nodes.push_back(Node{r.get(), Kind::Return, nullptr, {}});
  if (p.master) {
    pl.master = static_cast<uint32_t>(pl.nodes.size());
    pl.nodes.push_back(Node{p.master.get(), Kind::Master, nullptr, {}});
  }
  const auto n = static_cast<uint32_t>(pl.nodes.size());
  for (uint32_t i = 0; i < n; ++i) pl.indexOf[pl.nodes[i].track->id.value] = i;

  // Routing.
  auto inside = [&](const Track& group, TrackId id) {  // id is group itself or one of its members
    if (group.id == id) return true;
    struct Find {
      TrackId id;
      bool operator()(const std::vector<TrackPtr>& list) const {
        for (const TrackPtr& t : list)
          if (t->id == id || (*this)(t->children)) return true;
        return false;
      }
    };
    return Find{id}(group.children);
  };
  pl.dest.assign(n, graph::kNone);
  for (uint32_t i = 0; i < n; ++i) {
    const Node& nd = pl.nodes[i];
    if (nd.kind == Kind::Master) continue;
    const Output& op = nd.track->mixer.output;
    uint32_t d = pl.master;
    switch (op.kind) {
      case OutputKind::Default:
        if (nd.parent != nullptr) d = pl.indexOf.at(nd.parent->id.value);
        break;
      case OutputKind::Master: break;
      case OutputKind::Track:
        if (const Track* target = findTrackPtr(p, op.track); target != nullptr && target->kind == TrackKind::Group) {
          const auto it = pl.indexOf.find(op.track.value);
          if (it == pl.indexOf.end()) d = graph::kNone;  // a deactivated group plays nothing (M3 review L1)
          else if (!inside(*nd.track, op.track)) d = it->second;  // (a group cannot feed itself: the master)
        }
        break;
      case OutputKind::None: d = graph::kNone; break;
    }
    pl.dest[i] = d;
  }

  // Sends: main tracks first, then returns, each in track order; a send that closes a loop is delayed.
  std::vector<std::vector<uint32_t>> adj(n);
  for (uint32_t i = 0; i < n; ++i)
    if (pl.dest[i] != graph::kNone) adj[i].push_back(pl.dest[i]);
  std::vector<uint8_t> seen(n);
  std::vector<uint32_t> stack;
  auto reaches = [&](uint32_t from, uint32_t to) {
    std::fill(seen.begin(), seen.end(), uint8_t{0});
    stack.assign(1, from);
    seen[from] = 1;
    while (!stack.empty()) {
      const uint32_t v = stack.back();
      stack.pop_back();
      if (v == to) return true;
      for (uint32_t w : adj[v])
        if (!seen[w]) {
          seen[w] = 1;
          stack.push_back(w);
        }
    }
    return false;
  };
  auto addSends = [&](uint32_t s) {
    const Node& sn = pl.nodes[s];
    for (uint32_t r = mainCount; r < n; ++r) {
      if (pl.nodes[r].kind != Kind::Return || r == s) continue;
      const Send* stored = storedSend(*sn.track, pl.nodes[r].track->id);
      const bool feedback = reaches(r, s);
      SendLink l;
      l.from = s;
      l.to = r;
      l.conditional = sn.kind == Kind::Return || feedback;
      if (l.conditional && stored == nullptr) continue;
      l.pre = stored != nullptr && stored->preFader;
      l.delayed = feedback;
      pl.sends.push_back(l);
      adj[s].push_back(r);
    }
  };
  for (uint32_t s = 0; s < mainCount; ++s) addSends(s);
  for (uint32_t s = mainCount; s < n; ++s)
    if (pl.nodes[s].kind == Kind::Return) addSends(s);
  if (lib != nullptr && lib->cables != nullptr)  // RT.2
    for (const Wire& w : lib->cables->audioIns) pl.audioIn.emplace(w.recordInput.value, &w);
  return pl;
}

// ---- IR construction ---------------------------------------------------------------------------------------------

// Fixed NodeIds of a role's own nodes (< kEntityNodeBase): never renumbered, so their state keys never move.
enum Fixed : uint32_t {
  kVolume = 1, kPan, kGate, kSendGate, kMute,
  kIn = 8, kOut, kPost, kPre, kDone,
  kInstrument = 16, kVoiceSum,
  kC0 = 20, kC1, kCHalf, kCFloor, kCQuarterPi, kCHalfPi, kCTime,
  kCPitchCentre,  // BR.AL: a pitch source's cents are from middle C (wire_depth.h kPitchCentreHz)
  kVolLe = 32, kVolDb, kVg, kUnmuted, kGateOut, kGateSends, kGOut, kGPost,
  kPanA = 40, kPanB, kTheta, kPl, kPr,
  kOutL = 48, kOutR, kOutPack, kOutGain, kPostL, kPostR, kPostPack, kPostGain, kPreL, kPreR, kPrePack, kPreGain,
  kVDegree = 64, kVEquave, kVHz, kVCents, kVTuning, kTuneVoices,
  kSendAcc = 72,
  kClipPlayer = 80, kClipSlot,             // T5.3: an audio track's source and its slot constant
  kFrozenPlayer = 82, kFrozenSlot, kOwnExport,  // FZ.1: a frozen track's render player, its slot, `export own`
  kFrozenMono = 85,                             // FZ.2: a one-channel render's channel 0
  // TMM.10: a meta voice run's release (the declick ramp after note-off and the voice's end)
  kRelGate = 86, kRelNot, kRelRate, kRelSr, kRelStep, kRelPrev, kRelSub, kRelMax, kRelEnv, kRelMul, kRelLe, kRelDone,
  kCFreeZero = 98,  // TX.patching: a free device's unwired audio input (−0: an added zero the optimiser removes)
  // TX.pan-laws: the True Stereo law's 2×2 matrix (gainStages)
  kStPos = 100, kStNegPan, kStNeg, kStThP, kStThN, kStCosPIn, kStLL, kStLR, kStCosNIn, kStRR, kStRL, kStDirect,
  kStCross, kStL, kStR, kStSwap, kStGain, kStSum,
  // T6.1: an audio track's input and its monitor gate (x = clips·(1 − monitor) + track.in·monitor)
  kMonitor = 124, kTrackIn, kMonNot, kMonClips, kMonSum,
  kTrackInSlot = 129, kAudioInRec,  // RT.2: track.in's slot; `export rec` (an Audio In cable's signal, for the recorder)
  kPathAlign = 136,  // VS.15: the path's end, aligned with the other ways into the mixer
  kMeter = 131, kMeterL, kMeterR, kMeterPack, kMeterGain,  // BR.K: `export meter` (the output stage before its gate)
  kLiteralPool = 256,  // T4.1: device setting literals take ids kLiteralPool … kEntityNodeBase − 1 (per track), then those from kMorePoolBase on
};
// Per entity (nodeIdFor): a tuning node's nodes, a send's nodes.
enum TuningK : uint32_t { kTRef, kTPer, kTGen, kTSt, kTNode, kTTable, kTIndex };
enum SendK : uint32_t { kSIn, kSLevel, kSLe, kSDb, kSGain, kSDelay, kSAdd };

// `audio global stereo` (the ports' declared type, as the text form wrote them).
constexpr graph::PortType kStereo = graph::portType(graph::Kind::Infer, graph::Rate::Audio, graph::Poly::Global, 2);

class Ir {
public:
  explicit Ir(std::string name) : p_(std::move(name)) {}
  graph::Patch& patch() noexcept { return p_; }
  bool failed() const noexcept { return failed_; }

  // An input given as kPending is left unconnected (T4.8: a rack param's consumer, connected once its value is built).
  PortRef atom(std::string_view name, std::initializer_list<PortRef> ins, uint32_t id, uint16_t repeat = 0) {
    return atom(name, std::span<const PortRef>(ins.begin(), ins.size()), id, repeat);
  }
  PortRef atom(std::string_view name, std::span<const PortRef> ins, uint32_t id, uint16_t repeat = 0) {
    const NodeIndex n = take(p_.addAtom(graph::atomId(name), repeat), id);
    uint16_t i = 0;
    for (const PortRef& in : ins) {
      if (in.node != graph::kNone) p_.connect(in, PortRef{n, i});
      ++i;
    }
    return PortRef{n, 0};
  }
  // A constant: one node per id (a fixed constant is shared by everything that reads it).
  PortRef konst(double v, uint32_t id) {
    for (const auto& [cid, port] : consts_)
      if (cid == id) return port;
    const PortRef port{take(p_.addConst(graph::Constant::real(v)), id), 0};
    consts_.emplace_back(id, port);
    return port;
  }
  // A constant whose node has an id of its own (AQ.8: a driven control's ring slot).
  PortRef own(double v, uint32_t id) { return PortRef{take(p_.addConst(graph::Constant::real(v)), id), 0}; }
  // A literal of a device setting (T4.1): its own node, its id from the track's constant pool (stateless: the id
  // only has to be unique in the patch).
  PortRef literal(double v) { return PortRef{take(p_.addConst(graph::Constant::real(v)), pooledId()), 0}; }
  bool literalOverflow() const noexcept { return overflow_; }
  // FD.5: a stateless structural atom (`channel`, `pack`) with `inputs` inputs, its id from the same pool (the id only
  // has to be unique in the patch); its inputs are connected by the caller.
  NodeIndex pooled(std::string_view name, uint16_t inputs) {
    return take(p_.addAtom(graph::atomId(name), inputs), pooledId());
  }
  PortRef param(const std::string& name, double def, double lo, double hi, uint32_t id) {
    graph::ParamDecl d;
    d.defaultValue = graph::Constant::real(def);
    d.hasRange = true;
    d.rangeMin = graph::Constant::real(lo);
    d.rangeMax = graph::Constant::real(hi);
    return PortRef{take(p_.addParam(name, std::move(d)), id), 0};
  }
  PortRef input(const std::string& name, PortRef def, uint32_t id, graph::PortType type = kStereo) {
    const NodeIndex n = take(p_.addInput(name, type), id);
    p_.connect(def, PortRef{n, 0});
    return PortRef{n, 0};
  }
  // T4.7: a param with a callee's own declaration (a modulated device param, now a root param of the track patch).
  PortRef paramDecl(const std::string& name, graph::ParamDecl decl, uint32_t id) {
    return PortRef{take(p_.addParam(name, std::move(decl)), id), 0};
  }
  // FD.11: an id from the literal pool for a stateless node (unique in the patch is enough); 0 (a failed lowering) when
  // the pool is spent: after 768 it goes on from kMorePoolBase, with a million more (VS.49).
  uint32_t pooledId() {
    if (nextLiteral_ == kEntityNodeBase) nextLiteral_ = kMorePoolBase;
    if (nextLiteral_ == 0xFFFFFFFFu) {
      failed_ = true;
      overflow_ = true;
      return 0;
    }
    return nextLiteral_++;
  }
  // The ids given so far to nodes of `entities` (sorted) in their TuningNode and SendInput places, sorted.
  std::vector<uint32_t> takenBy(std::span<const uint32_t> entities) const {
    std::vector<uint32_t> out;
    uint32_t entity = 0, slot = 0;
    for (const uint32_t id : ids_)
      if (nodeEntity(id, entity, slot) && slot < 2 * kEntityNodeSlots && std::binary_search(entities.begin(), entities.end(), entity)) out.push_back(id);
    std::sort(out.begin(), out.end());
    return out;
  }
  // FD.10: a lane override's root param, its id from the literal pool (stateless: unique in the patch is enough).
  PortRef pooledParam(const std::string& name, graph::ParamDecl decl) {
    return PortRef{take(p_.addParam(name, std::move(decl)), pooledId()), 0};
  }
  void output(const std::string& name, graph::PortType type, PortRef value, uint32_t id) {
    const NodeIndex n = take(p_.addOutput(name, type), id);
    p_.connect(value, PortRef{n, 0});
  }
  void exportPort(const std::string& name, PortRef value, uint32_t id) {
    const NodeIndex n = take(p_.addExport(name), id);
    p_.connect(value, PortRef{n, 0});
  }
  NodeIndex call(graph::SubcircuitRef ref, uint32_t id) { return take(p_.addSubcircuit(std::move(ref)), id); }
  // The document-derived id node `n` gets at finish() (TX.mod-bands: CurveSite::value).
  graph::NodeId idOf(NodeIndex n) const noexcept { return graph::NodeId{n < ids_.size() ? ids_[n] : 0u}; }
  // Gives every node its document-derived id. Empty: done; else what is wrong: an entity id beyond nodeIdFor's range, or
  // two nodes that asked for one id (a bug here: the text names them and the entity's slot they share).
  std::string finish() {
    if (failed_) return "a document id too large for a stable node id (nodeIdFor)";
    std::vector<graph::NodeId> ids;
    ids.reserve(ids_.size());
    for (uint32_t v : ids_) ids.push_back(graph::NodeId{v});
    if (p_.setNodeIds(ids)) return {};
    std::unordered_map<uint32_t, NodeIndex> first;
    for (NodeIndex n = 0; n < ids_.size(); ++n) {
      const auto [it, own] = first.emplace(ids_[n], n);
      if (own) continue;
      std::string where = "node " + std::to_string(ids_[n]) + " of the track's own";
      uint32_t entity = 0, slot = 0;
      if (nodeEntity(ids_[n], entity, slot)) where = "place " + std::to_string(slot) + " of document id " + std::to_string(entity);
      return "two nodes ask for one id: " + nameOf(it->second) + " and " + nameOf(n) + " (" + where + ")";
    }
    return "its node ids do not fit the patch";
  }

private:
  std::string nameOf(NodeIndex n) const {
    const graph::Node& nd = p_.node(n);
    switch (nd.kind) {
      case graph::NodeKind::Atom: return "atom '" + std::string(graph::atomSignature(nd.atom).name) + "'";
      case graph::NodeKind::Const: return "a constant";
      case graph::NodeKind::Subcircuit: return "a call";
      case graph::NodeKind::Param: return "a param";
      case graph::NodeKind::Input: return "an input";
      default: return "an output";
    }
  }
  NodeIndex take(NodeIndex n, uint32_t id) {
    if (id == 0) failed_ = true;
    ids_.push_back(id);
    return n;
  }
  graph::Patch p_;
  std::vector<uint32_t> ids_;
  std::vector<std::pair<uint32_t, PortRef>> consts_;
  uint32_t nextLiteral_ = kLiteralPool;
  bool failed_ = false;
  bool overflow_ = false;
};

// TX.pan-laws: True Stereo, each input channel panned on its own (model.h PanMode::Stereo): x' = gain(x, (ll, rr)) +
// gain(swap(x), (rl, lr)), the four gains at block rate from the pan param and smoothed per sample like every mixer
// gain (one more smoothed pair per track; at the centre the cross pair is 0 and gain_add passes x' through).
PortRef stereoPan(Ir& ir, PortRef x, PortRef pan, PortRef c0, PortRef time) {
  const PortRef halfPi = ir.konst(std::numbers::pi / 2, kCHalfPi);
  const PortRef thP = ir.atom("mul", {ir.atom("max", {pan, c0}, kStPos), halfPi}, kStThP);
  const PortRef thN = ir.atom("mul", {ir.atom("max", {ir.atom("neg", {pan}, kStNegPan), c0}, kStNeg), halfPi}, kStThN);
  const PortRef ll = ir.atom("sin", {ir.atom("add", {thP, halfPi}, kStCosPIn)}, kStLL);  // cos: the left input, kept left
  const PortRef lr = ir.atom("sin", {thP}, kStLR);                                        //      moved right
  const PortRef rr = ir.atom("sin", {ir.atom("add", {thN, halfPi}, kStCosNIn)}, kStRR);
  const PortRef rl = ir.atom("sin", {thN}, kStRL);
  const PortRef swap = ir.atom("pack", {ir.atom("channel", {x, ir.konst(1.0, kC1)}, kStR), ir.atom("channel", {x, c0}, kStL)}, kStSwap, 2);
  // start 1: the direct pair begins at its target (a switch to this law does not duck the track while it fades in).
  const PortRef direct = ir.atom("gain", {x, ir.atom("pack", {ll, rr}, kStDirect, 2), time, ir.konst(1.0, kC1)}, kStGain);
  return ir.atom("gain_add", {direct, swap, ir.atom("pack", {rl, lr}, kStCross, 2), time}, kStSum);
}

// The gain stages (see lower.h): x → out (and for senders post / pre exports). `mode`: the pan law (model.h PanMode).
void gainStages(Ir& ir, Kind kind, PanMode mode, PortRef x, float smoothingMs) {
  const PortRef volume = ir.param("volume", 0.0, kMinVolumeDb, kMaxVolumeDb, kVolume);
  const PortRef pan = ir.param("pan", 0.0, -1.0, 1.0, kPan);
  const PortRef c0 = ir.konst(0.0, kC0), c1 = ir.konst(1.0, kC1);
  const PortRef time = ir.konst(static_cast<double>(smoothingMs) * 1e-3, kCTime);
  const PortRef vg = ir.atom("select", {ir.atom("le", {volume, ir.konst(kMinVolumeDb, kCFloor)}, kVolLe), c0,
                                        ir.atom("db_to_gain", {volume}, kVolDb)},
                             kVg);
  // The law's gains (block rate: the pan is a param), folded into each stage's one smoothed gain (TX.pan-laws).
  PortRef pl, pr;
  switch (mode) {
    case PanMode::ConstantPower: {  // −3 dB per side at the centre
      const PortRef th = ir.atom("mul", {ir.atom("add", {pan, c1}, kPanA), ir.konst(std::numbers::pi / 4, kCQuarterPi)}, kTheta);
      pl = ir.atom("sin", {ir.atom("add", {th, ir.konst(std::numbers::pi / 2, kCHalfPi)}, kPanB)}, kPl);
      pr = ir.atom("sin", {th}, kPr);
      break;
    }
    case PanMode::Linear: {  // −6 dB per side at the centre
      const PortRef half = ir.konst(0.5, kCHalf);
      pl = ir.atom("mul", {ir.atom("sub", {c1, pan}, kPanA), half}, kPl);
      pr = ir.atom("mul", {ir.atom("add", {c1, pan}, kPanB), half}, kPr);
      break;
    }
    case PanMode::Stereo:  // the 2×2 matrix before the stages; the stages carry the volume and gates only
      x = stereoPan(ir, x, pan, c0, time);
      pl = pr = c1;
      break;
    case PanMode::Balance:  // 0 dB at the centre, never above it
      pl = ir.atom("min", {c1, ir.atom("sub", {c1, pan}, kPanA)}, kPl);
      pr = ir.atom("min", {c1, ir.atom("add", {c1, pan}, kPanB)}, kPr);
      break;
  }
  auto stage = [&](PortRef g, uint32_t l, uint32_t r, uint32_t pack, uint32_t gain) {
    const PortRef gl = ir.atom("mul", {pl, g}, l), gr = ir.atom("mul", {pr, g}, r);
    return ir.atom("gain", {x, ir.atom("pack", {gl, gr}, pack, 2), time}, gain);
  };
  if (kind == Kind::Master) {
    ir.output("out", kStereo, stage(vg, kOutL, kOutR, kOutPack, kOutGain), kOut);
    return;
  }
  const PortRef gate = ir.param("gate", 1.0, 0.0, 1.0, kGate);
  const PortRef sendGate = ir.param("sendGate", 1.0, 0.0, 1.0, kSendGate);
  const PortRef mute = ir.param("mute", 0.0, 0.0, 1.0, kMute);
  const PortRef unmuted = ir.atom("lt", {mute, ir.konst(0.5, kCHalf)}, kUnmuted);
  const PortRef go = ir.atom("select", {unmuted, gate, c0}, kGateOut);
  const PortRef so = ir.atom("select", {unmuted, sendGate, c0}, kGateSends);
  ir.output("out", kStereo, stage(ir.atom("mul", {vg, go}, kGOut), kOutL, kOutR, kOutPack, kOutGain), kOut);
  ir.exportPort("post", stage(ir.atom("mul", {vg, so}, kGPost), kPostL, kPostR, kPostPack, kPostGain), kPost);
  ir.exportPort("pre", stage(so, kPreL, kPreR, kPrePack, kPreGain), kPre);
  // BR.K (2026-11-28_00-39-05): what the track's meter reads: the output stage without the mute / solo gate, so a
  // muted or solo-muted track still shows what it plays (Live's meters move on a muted track). One more smoothed
  // stereo gain per track per block (the gate cannot be divided back out of a closed `out`).
  ir.exportPort("meter", stage(vg, kMeterL, kMeterR, kMeterPack, kMeterGain), kMeter);
}

std::string patchName(const Node& n) {
  const std::string id = std::to_string(n.track->id.value);
  switch (n.kind) {
    case Kind::Midi: return "Midi" + id;
    case Kind::Group: return "Group" + id;
    case Kind::Return: return "Return" + id;
    case Kind::Master: return "Master" + id;
    case Kind::Audio: return "Audio" + id;
  }
  return id;
}

// ---- Device chains (T4.1; racks T4.8) ------------------------------------------------------------------------------

// What a device patch is, read from its declarations (devices.h describeDevice applies the same rule): an instrument
// has no non-const `in` and a per-voice first `out`.
bool calleeIsInstrument(const graph::Patch& p) noexcept {
  bool audioIn = false, voiceOut = false, haveOut = false;
  for (graph::NodeIndex v = 0; v < p.nodeCount(); ++v) {
    const graph::Node& nd = p.node(v);
    if (nd.kind == graph::NodeKind::Input && p.outputType(v, 0).rate != graph::Rate::Const) audioIn = true;
    if (nd.kind == graph::NodeKind::Output && !haveOut) {
      haveOut = true;
      voiceOut = p.inputType(v, 0).poly == graph::Poly::Voice;
    }
  }
  return !audioIn && voiceOut;
}

// A real `param` of a callee: its pin (the signature index: the `in`s, then the params) and its declaration node.
struct ParamPin {
  uint16_t pin = 0;
  NodeIndex node = graph::kNone;
};
std::optional<ParamPin> realParamPin(const graph::Patch& callee, std::string_view name) noexcept {
  uint32_t ins = 0;
  for (NodeIndex v = 0; v < callee.nodeCount(); ++v)
    if (callee.node(v).kind == graph::NodeKind::Input) ++ins;
  uint32_t ordinal = 0;
  for (NodeIndex v = 0; v < callee.nodeCount(); ++v) {
    if (callee.node(v).kind != graph::NodeKind::Param) continue;
    if (callee.nodeName(v) == name && callee.paramDecl(v).kind == graph::Kind::Real)
      return ParamPin{static_cast<uint16_t>(ins + ordinal), v};
    ++ordinal;
  }
  return std::nullopt;
}

// TX.patching: a param's declared range in its normalised unit (what the patch reads: Hz, seconds, linear gain for a dB
// param, cents); false without one.
bool paramRangeOf(const graph::ParamDecl& d, double& lo, double& hi) noexcept {
  if (!d.hasRange) return false;
  lo = d.rangeMin.value();
  hi = d.rangeMax.value();
  return std::isfinite(lo) && std::isfinite(hi) && hi >= lo;
}
// TX.patching: a param marked @wrap (a phase: its patch wraps it, so an added signal is not clamped to its range).
bool paramWraps(const graph::ParamDecl& d) noexcept {
  return std::any_of(d.attrs.begin(), d.attrs.end(), [](const graph::Attr& a) { return a.name == "wrap"; });
}
// TMM.18: a param marked @signed (the Phase accumulator's frequency): an added signal may take it below its knob range,
// to −max(|lo|, |hi|); it is clamped to ±max(|lo|, |hi|) instead of [lo, hi].
bool paramSigned(const graph::ParamDecl& d) noexcept {
  return std::any_of(d.attrs.begin(), d.attrs.end(), [](const graph::Attr& a) { return a.name == "signed"; });
}
// TX.knob-curves: whether wire `w` into a param whose patch takes its wires after its own law (an `in <param>_add`
// beside it, user patch text) goes there: a Raw wire; a Depth wire (MD.1) never — it adds to the knob's position. (GU.4: no meta type has such a
// param any more: the VCA, whose `value` was one, is a group preset whose knob is a value block's curve.)
bool addsAfterLaw(const Wire& w, const Device&) { return w.raw(); }

// TX.patching: the number of `out`s of a callee (its signature's outputs before its exports).
uint32_t outputCount(const graph::Patch& callee) noexcept {
  uint32_t n = 0;
  for (NodeIndex v = 0; v < callee.nodeCount(); ++v) n += callee.node(v).kind == graph::NodeKind::Output ? 1u : 0u;
  return n;
}
// TX.patching: the signature index (the `out`s, then the exports) of a callee's output named `name`, or kNone.
// TX.bool-real: a bool `out` (a comparison's, `done`) is a signal too: its 0 / 1 (graph::infer converts it where it
// reaches a real input).
uint32_t signalOutput(const graph::Patch& callee, std::string_view name) noexcept {
  const uint32_t outs = outputCount(callee);
  uint32_t o = 0, e = 0;
  for (NodeIndex v = 0; v < callee.nodeCount(); ++v) {
    const graph::NodeKind k = callee.node(v).kind;
    if (k == graph::NodeKind::Output) {
      if (callee.nodeName(v) == name) return o;
      ++o;
    } else if (k == graph::NodeKind::Export) {
      if (callee.nodeName(v) == name) return outs + e;
      ++e;
    }
  }
  return graph::kNone;
}
// TX.bool-real: whether a callee's output `port` (its signature index: the `out`s, then the exports) is a declared bool
// `out` (a comparison's, `done`).
bool boolOutput(const graph::Patch& callee, uint32_t port) noexcept {
  uint32_t o = 0;
  for (NodeIndex v = 0; v < callee.nodeCount(); ++v)
    if (callee.node(v).kind == graph::NodeKind::Output && o++ == port)
      return callee.inputType(v, 0).kind == graph::Kind::Bool;
  return false;
}
// TX.groups: the declared width of a callee's output `port` (its signature index: the `out`s, then the exports; an
// export carries its first channel's kind of signal: treated as mono).
uint16_t declaredOutWidth(const graph::Patch& callee, uint32_t port) noexcept {
  uint32_t o = 0;
  for (NodeIndex v = 0; v < callee.nodeCount(); ++v)
    if (callee.node(v).kind == graph::NodeKind::Output && o++ == port) return callee.inputType(v, 0).width;
  return graph::kWidthMono;
}
// TX.patching: the signature index of a callee's non-const, non-bool `in` named `name` (a wire target), or kNone.
uint32_t signalInput(const graph::Patch& callee, std::string_view name) noexcept {
  uint32_t ordinal = 0;
  for (NodeIndex v = 0; v < callee.nodeCount(); ++v) {
    if (callee.node(v).kind != graph::NodeKind::Input) continue;
    if (callee.nodeName(v) == name) {
      const graph::PortType& t = callee.outputType(v, 0);
      return t.rate == graph::Rate::Const ? graph::kNone : ordinal;
    }
    ++ordinal;
  }
  return graph::kNone;
}
// SM.3: whether the callee's `in` number `ordinal` is a Bool (a gate: the Envelope's, the Sampler's). Its wires arrive
// as reals (TX.bool-real) and are summed as into any input; the gate reads sum > 0 (lowerSites).
bool boolInput(const graph::Patch& callee, uint32_t ordinal) noexcept {
  uint32_t o = 0;
  for (NodeIndex v = 0; v < callee.nodeCount(); ++v)
    if (callee.node(v).kind == graph::NodeKind::Input && o++ == ordinal)
      return callee.outputType(v, 0).kind == graph::Kind::Bool;
  return false;
}

// A lowered device (in a track's flat list).
struct LDev {
  const Device* device = nullptr;
  const graph::Patch* callee = nullptr;  // its patch
  // Its signal is per voice: an instrument group's member that runs per note (IG.1-2).
  bool voice = false;
  // TX.groups-fix1: a switched-off free device passing its chain input to its main output (callee: its pass__ patch).
  bool bypass = false;
  bool offPath = false;  // TX.all-free: a block off its track's main path (called after the path, played by its wires)
  // A voice context's block lowered here (IG.1-2: an instrument group: it plays its source's notes; its `done` joins
  // the track's).
  bool plays = false;
  bool top = false;  // TX.all-free-fix1: a block of the track itself
  // IG.1-2 (lower.h "Voice contexts"): REMOTE — the block, on this track's main path, of a voice context lowered in
  // another track's patch (its source's): not called here; what the path hears after it is its output, imported
  // (`in v<device>`). HOSTED — a device of another track's voice context lowered in this (its source's) patch.
  bool remote = false;
  bool hosted = false;
  uint32_t host = graph::kNone;  // remote: the plan node lowering it
  // IG.1-2: a meta module heading a MIDI track's path outside every context: its chain input reads the newest note.
  bool notesIn = false;
};
// The lowered device tree of one track.
struct TrackDevs {
  std::vector<LDev> devs;
  std::vector<uint32_t> top;  // the track's main path (TX.all-free: its blocks in signal order, the series the chain was)
  std::vector<uint32_t> offPath;  // TX.all-free: its blocks off the main path (called, played by their wires), list order
  // IG.1-2: the voice contexts' blocks lowered here (indices into devs): their `done`s are the track's (the AND).
  std::vector<uint32_t> contexts;
  bool complete = true;  // TX.all-free: the main path reaches the mixer (else the mixer hears only the wires into it)
  struct PendingFree {
    const Device* device = nullptr;
    const graph::Patch* callee = nullptr;
    bool bypass = false;  // TX.groups-fix1: switched off, passing its chain input on
    bool plays = false;   // IG.1-2: a voice context's block (an instrument group)
    bool hosted = false;  // IG.1-2: of another track's context
  };
  std::vector<PendingFree> pendingFree;  // lowerList → lowerTree
  bool voices = false;  // the track plays voices (IG.1-2: something plays or reads its notes)

  size_t size() const noexcept { return devs.size(); }
  bool empty() const noexcept { return devs.empty(); }
  const LDev& operator[](size_t i) const noexcept { return devs[i]; }
};

// Whether a device list's first active device lowers as an instrument that plays.
bool listLowersInstrument(const std::vector<DevicePtr>& list, const Callees* lib) {
  if (lib == nullptr) return false;
  {
    for (const DevicePtr& d : list) {
      if (!d->active || lib->isOffPath(*d)) continue;  // TX.all-free: a block off the main path is not in the flow
      // TMM.10-fix1: it plays when its chain input takes the note source (TX.groups-fix1: a group there too)
      if ((isMetaDevice(*d) || isGroupDevice(*d)) && lib->readsNotes(*d) && lib->find(*d) != nullptr) return true;
      break;
    }
  }
  return false;
}

bool lowersInstrument(const Track& t, const Callees* lib) noexcept {
  if (t.kind != TrackKind::Midi || lib == nullptr) return false;
  const Flow* f = lib->cables != nullptr ? lib->cables->flowOf(t) : nullptr;  // TX.all-free: along its main path
  return listLowersInstrument(f != nullptr ? f->list : t.devices, lib);
}

// IG.1-2 (lower.h "Voice contexts"): where a track's blocks are lowered. A voice context is lowered in its notes
// source's patch: its block and members are HOSTED there when that is another track's (`elsewhere`: device id → the plan
// node lowering it); on its own track only a REMOTE placeholder stands on the path for it.
struct TrackScope {
  const std::unordered_map<uint32_t, uint32_t>* elsewhere = nullptr;
  bool hostedList = false;  // the list is another track's context, lowered here (every block off the path)
};

// Lowers a track's block list into `td` (its indices into `out`): active devices whose patch is in the library and of
// their kind. `missing`: devices bypassed because their patch is not in the library or not of their kind (an atom block
// whose patch reads as an instrument's). `list` is a track's blocks (its main path, then the blocks off it) with
// `scope`. A group plays its context (GroupNotes) when it is an instrument group, else it is an audio block. A meta module heading a MIDI track's path is single-signal: its chain input reads the
// newest note (LDev::notesIn).
void lowerList(TrackDevs& td, const std::vector<DevicePtr>& list, bool instrumentAllowed, const Callees* lib,
               std::vector<DeviceId>* missing, std::vector<uint32_t>& out, const TrackScope& scope = {}) {
  for (const DevicePtr& d : list) {
    const bool hostedTop = scope.hostedList;
    const bool off = hostedTop || (lib != nullptr && lib->isOffPath(*d));
    const VoiceContext* vc = lib != nullptr ? lib->contextOf(d->id) : nullptr;
    // IG.1-2: a block of a context lowered in another track's patch: a placeholder on the path, else nothing here.
    if (!scope.hostedList && scope.elsewhere != nullptr)
      if (const auto it = scope.elsewhere->find(d->id.value); it != scope.elsewhere->end()) {
        if (!off && vc != nullptr && vc->block == d.get() && d->active) {
          out.push_back(static_cast<uint32_t>(td.devs.size()));
          LDev ld{d.get(), nullptr, false};
          ld.top = ld.remote = true;
          ld.host = it->second;
          td.devs.push_back(ld);
        }
        continue;
      }
    if (!d->active) {
      // TX.groups-fix1: a switched-off free device whose output a wire reads passes its chain input there.
      if (off)
        if (const auto it = lib->bypass.find(d->id.value); it != lib->bypass.end())
          td.pendingFree.push_back({d.get(), it->second, true, false, hostedTop});
      continue;
    }
    const bool staged = isMetaDevice(*d) || isGroupDevice(*d);
    const bool notesHere = instrumentAllowed && out.empty();  // the list's notes reach it along the list
    const bool contextBlock = vc != nullptr && vc->block == d.get();  // IG.1-2: an instrument group
    const graph::Patch* callee = lib != nullptr ? lib->find(*d) : nullptr;
    // (A chain meta device is its list's instrument by its stage, not by its expansion's ports.)
    if (callee == nullptr || (!staged && calleeIsInstrument(*callee))) {
      if (missing != nullptr) missing->push_back(d->id);
      continue;
    }
    if (off) {  // TX.patching / TX.all-free: off the main path; called, never chained
      td.pendingFree.push_back({d.get(), callee, false, contextBlock, hostedTop});
      continue;
    }
    out.push_back(static_cast<uint32_t>(td.devs.size()));
    LDev ld{d.get(), callee, false};
    ld.top = true;
    ld.plays = contextBlock;
    ld.notesIn = notesHere && isMetaDevice(*d) && lib != nullptr && lib->readsNotes(*d);
    if (ld.plays) td.contexts.push_back(static_cast<uint32_t>(td.devs.size()));
    td.devs.push_back(ld);
  }
}

// The plan node lowering each device of a voice context whose source is another track than its own (IG.1-2): the
// source's node (only while both tracks are lowered).
std::unordered_map<uint32_t, uint32_t> hostedElsewhere(const Plan& pl, const Callees* lib) {
  std::unordered_map<uint32_t, uint32_t> out;
  if (lib == nullptr || lib->contexts == nullptr) return out;
  for (const VoiceContext& c : lib->contexts->list) {
    if (c.source == c.home->id) continue;
    const auto host = pl.indexOf.find(c.source.value);
    const auto home = pl.indexOf.find(c.home->id.value);
    if (host == pl.indexOf.end() || home == pl.indexOf.end()) continue;
    out.emplace(c.block->id.value, host->second);
    for (const Device* d : groupMembersDeep(c.home->devices, c.block->id)) out.emplace(d->id.value, host->second);
  }
  return out;
}

TrackDevs lowerTree(const Plan& pl, const Node& n, const Callees* lib, std::vector<DeviceId>* missing,
                    const std::unordered_map<uint32_t, uint32_t>& elsewhere) {
  TrackDevs td;
  // TX.all-free: the track's blocks in flow order: its main path in signal order (lowered as the chain was: the same
  // IR), then the blocks off it (free). A path that does not reach the mixer leaves the mixer only its wires.
  const Flow* flow = lib != nullptr && lib->cables != nullptr ? lib->cables->flowOf(*n.track) : nullptr;
  if (flow != nullptr) td.complete = flow->path.complete;
  TrackScope scope;
  scope.elsewhere = &elsewhere;
  lowerList(td, flow != nullptr ? flow->list : n.track->devices, n.kind == Kind::Midi, lib, missing, td.top, scope);
  // IG.1-2: the voice contexts other tracks' blocks make with this track's notes, lowered here (off the path).
  const uint32_t self = pl.indexOf.at(n.track->id.value);
  if (lib != nullptr && lib->contexts != nullptr && n.kind == Kind::Midi)
    for (const VoiceContext& c : lib->contexts->list) {
      if (c.source != n.track->id || c.home == n.track) continue;
      const auto it = elsewhere.find(c.block->id.value);
      if (it == elsewhere.end() || it->second != self) continue;
      std::vector<DevicePtr> list;
      for (const DevicePtr& d : c.home->devices)
        if (d.get() == c.block || groupContains(c.home->devices, c.block->id, d->id)) list.push_back(d);
      std::vector<uint32_t> unused;
      TrackScope hosted;
      hosted.hostedList = true;
      lowerList(td, list, false, lib, missing, unused, hosted);
    }
  // TX.patching: the free devices, after every device of the series. IG.1-2: a member of an instrument group that runs
  // per note is a voice device (wires into it stay per voice); every other free device is single-signal.
  for (const TrackDevs::PendingFree& pf : td.pendingFree) {
    const uint32_t k = static_cast<uint32_t>(td.devs.size());
    td.offPath.push_back(k);
    const bool perNote = lib != nullptr && lib->runsPerNote(pf.device->id);
    // (GU.2: a nested group inside an instrument group that runs per note is a voice device too: GroupVoice.)
    LDev ld{pf.device, pf.callee, perNote};
    ld.bypass = pf.bypass;
    ld.offPath = true;
    ld.hosted = pf.hosted;
    const VoiceContext* vc = lib != nullptr ? lib->blockContext(pf.device->id) : nullptr;
    ld.plays = pf.plays && vc != nullptr && vc->block == pf.device;  // a context's block (its `done` is the track's)
    ld.top = true;
    if (ld.plays) td.contexts.push_back(k);
    td.devs.push_back(ld);
  }
  td.pendingFree.clear();
  // The track plays voices when its notes play or are read anywhere (Callees::voicedTracks).
  td.voices = n.kind == Kind::Midi && lib != nullptr && lib->voicedTracks.count(n.track->id.value) != 0;
  return td;
}

// The lowered devices of every plan node (`missing`: as lowerList).
std::vector<TrackDevs> allDevices(const Plan& pl, const Callees* lib, std::vector<DeviceId>* missing) {
  std::vector<TrackDevs> out(pl.nodes.size());
  const std::unordered_map<uint32_t, uint32_t> elsewhere = hostedElsewhere(pl, lib);
  for (size_t i = 0; i < pl.nodes.size(); ++i) out[i] = lowerTree(pl, pl.nodes[i], lib, missing, elsewhere);
  return out;
}
// ---- Modulation wires (T4.7): which ports depend on which without a delay ------------------------------------------

// Whether input 0 of `atom` breaks a loop as the scheduler sees it (schedule.cpp: z1.x and the delay lines' x have
// split kernels; phasor's `hz` and the other PortSpec::delayed inputs have none, so a loop through them still needs a
// z1: PATCH_LANGUAGE §3, QUESTIONS Q43).
bool splitsLoops(graph::AtomId atom) noexcept {
  const graph::KernelMapping& m = graph::kernelMapping(atom);
  if (m.lowering != graph::Lowering::Kernel) return false;
  return m.kernel == dsp::Atom::Z1 || m.kernel == dsp::Atom::DelayLinear || m.kernel == dsp::Atom::DelayCubic ||
         m.kernel == dsp::Atom::DelayAllpass || m.kernel == dsp::Atom::DelayWhole || m.kernel == dsp::Atom::DelayFade;
}

// For a patch: which inputs of its signature (its `in`s then its `param`s, subcircuitSignature order) each of its
// outputs (`out`s then `export`s) depends on WITHOUT a delay the scheduler can split a loop at. Conservative (a
// dependency may be reported that a finer analysis would drop, never the reverse): an atom's outputs depend on all its
// inputs except z1's and the delay lines' signal input (splitsLoops); a solve block's
// unknowns on everything its equations read; a subcircuit call as its callee says (recursively; a callee missing from
// the library, or recursion: all its inputs). Memoised per patch (the library's patches live as long as the analysis).
class PortDeps {
public:
  struct Matrix {
    uint32_t ins = 0, words = 1;
    std::vector<std::vector<uint64_t>> outs;  // per output: a bitset over the inputs
    bool dep(uint32_t o, uint32_t i) const noexcept {
      return o < outs.size() && i < ins && ((outs[o][i / 64] >> (i % 64)) & 1u) != 0;
    }
  };
  explicit PortDeps(const graph::PatchLibrary* lib) : lib_(lib) {}
  const Matrix& of(const graph::Patch& p);

private:
  const graph::PatchLibrary* lib_;
  std::unordered_map<const graph::Patch*, Matrix> memo_;  // node-based: references stay valid as it grows
  std::vector<const graph::Patch*> active_;               // recursion guard
};

const PortDeps::Matrix& PortDeps::of(const graph::Patch& p) {
  if (const auto it = memo_.find(&p); it != memo_.end()) return it->second;
  using graph::NodeKind;
  const uint32_t nn = p.nodeCount();
  std::vector<uint32_t> sigIndex(nn, graph::kNone);
  uint32_t ins = 0;
  for (NodeIndex n = 0; n < nn; ++n)
    if (p.node(n).kind == NodeKind::Input) sigIndex[n] = ins++;
  for (NodeIndex n = 0; n < nn; ++n)
    if (p.node(n).kind == NodeKind::Param) sigIndex[n] = ins++;
  const uint32_t words = std::max(1u, (ins + 63) / 64);
  // Callees first (so the fixpoint below never recurses).
  std::vector<const Matrix*> callee(nn, nullptr);
  active_.push_back(&p);
  for (NodeIndex n = 0; n < nn; ++n) {
    if (p.node(n).kind != NodeKind::Subcircuit || lib_ == nullptr) continue;
    const graph::Patch* c = lib_->find(p.subcircuit(n).patch);
    if (c != nullptr && std::find(active_.begin(), active_.end(), c) == active_.end()) callee[n] = &of(*c);
  }
  active_.pop_back();
  std::vector<std::vector<NodeIndex>> equations(p.solveCount());
  for (NodeIndex n = 0; n < nn; ++n)
    if (p.node(n).kind == NodeKind::Equation && p.node(n).payload < equations.size()) equations[p.node(n).payload].push_back(n);
  const graph::Adjacency adj = p.adjacency();
  std::vector<uint64_t> bits(static_cast<size_t>(p.portCount()) * words, 0);  // per flat output port
  auto outBits = [&](NodeIndex n, uint32_t o) { return bits.data() + static_cast<size_t>(p.flatOutput(n, o)) * words; };
  auto drv = [&](NodeIndex n, uint32_t i) -> const uint64_t* {
    const graph::WireIndex w = adj.driver[p.flatInput(n, i)];
    if (w == graph::kNone) return nullptr;
    const graph::Wire& wr = p.wire(w);
    return outBits(wr.from.node, wr.from.port);
  };
  std::vector<uint64_t> acc(words);
  auto orInto = [&](const uint64_t* src) {
    if (src != nullptr)
      for (uint32_t k = 0; k < words; ++k) acc[k] |= src[k];
  };
  bool changed = false;
  auto store = [&](NodeIndex n, uint32_t o) {
    uint64_t* d = outBits(n, o);
    for (uint32_t k = 0; k < words; ++k)
      if ((d[k] | acc[k]) != d[k]) {
        d[k] |= acc[k];
        changed = true;
      }
  };
  for (NodeIndex n = 0; n < nn; ++n)
    if (sigIndex[n] != graph::kNone) outBits(n, 0)[sigIndex[n] / 64] |= uint64_t{1} << (sigIndex[n] % 64);
  do {
    changed = false;
    for (NodeIndex n = 0; n < nn; ++n) {
      const graph::Node& nd = p.node(n);
      std::fill(acc.begin(), acc.end(), uint64_t{0});
      switch (nd.kind) {
        case NodeKind::Atom: {
          for (uint32_t i = 0; i < nd.numInputs; ++i)
            if (!(i == 0 && splitsLoops(nd.atom))) orInto(drv(n, i));
          for (uint32_t o = 0; o < nd.numOutputs; ++o) store(n, o);
          break;
        }
        case NodeKind::Subcircuit:
          for (uint32_t o = 0; o < nd.numOutputs; ++o) {
            std::fill(acc.begin(), acc.end(), uint64_t{0});
            for (uint32_t i = 0; i < nd.numInputs; ++i)
              if (callee[n] == nullptr || callee[n]->dep(o, i)) orInto(drv(n, i));
            store(n, o);
          }
          break;
        case NodeKind::Input:  // its default expression (when unconnected)
          if (nd.numInputs > 0) orInto(drv(n, 0));
          store(n, 0);
          break;
        case NodeKind::Unknown:
          for (uint32_t i = 0; i < nd.numInputs; ++i) orInto(drv(n, i));
          if (nd.payload < equations.size())
            for (const NodeIndex e : equations[nd.payload])
              for (uint32_t i = 0; i < p.node(e).numInputs; ++i) orInto(drv(e, i));
          store(n, 0);
          break;
        default: break;  // Const, Param (seeded), Output, Export, Equation: no outputs to compute
      }
    }
  } while (changed);
  Matrix m;
  m.ins = ins;
  m.words = words;
  for (const NodeKind k : {NodeKind::Output, NodeKind::Export})
    for (NodeIndex n = 0; n < nn; ++n) {
      if (p.node(n).kind != k) continue;
      const uint64_t* d = p.node(n).numInputs > 0 ? drv(n, 0) : nullptr;
      m.outs.emplace_back(d != nullptr ? std::vector<uint64_t>(d, d + words) : std::vector<uint64_t>(words, 0));
    }
  return memo_.emplace(&p, std::move(m)).first->second;
}

// The Input node of a callee's `in` number `ordinal` (signature order).
NodeIndex inputNode(const graph::Patch& callee, uint32_t ordinal) noexcept {
  for (NodeIndex v = 0; v < callee.nodeCount(); ++v)
    if (callee.node(v).kind == graph::NodeKind::Input && ordinal-- == 0) return v;
  return graph::kNone;
}
// The signature index of a callee's first non-const `in` (the audio input), or kNone.
uint32_t audioInIndex(const graph::Patch& callee) noexcept {
  uint32_t ordinal = 0;
  for (NodeIndex v = 0; v < callee.nodeCount(); ++v) {
    if (callee.node(v).kind != graph::NodeKind::Input) continue;
    if (callee.outputType(v, 0).rate != graph::Rate::Const) return ordinal;
    ++ordinal;
  }
  return graph::kNone;
}

// FD.5 (lower.h "Lane mask"): the lane mask of lowered device `d`: its cable's lane count and the lanes it does NOT
// process (bits below that count); lanes 0: no mask — not on a lane cable (lanes.h LaneWidths::on), every lane on,
// switched off (it passes every lane already), or no main input to pass. SL.1: `shape`: the cable's lanes and kind (a
// bit is a LANE: both channels of a stereo lane).
struct LaneMask {
  uint32_t lanes = 0, off = 0;
  LaneShape shape;
};
LaneMask laneMaskOf(const Callees* lib, const LDev& d) noexcept {
  if (lib == nullptr || lib->cables == nullptr || lib->cables->lanes.on.empty() || d.device == nullptr || d.callee == nullptr ||
      d.bypass || d.remote || d.plays)
    return {};
  const uint32_t off = laneMaskOff(*d.device);
  if (off == 0) return {};
  const LaneShape shape = lib->cables->lanes.onShape(d.device->id);
  const uint32_t lanes = shape.lanes;
  const uint32_t on = laneMaskOn(off, lanes);
  if (lanes == 0 || on == 0 || audioInIndex(*d.callee) == graph::kNone) return {};
  return {lanes, on, shape};
}

// FD.10 (lower.h "Lane tabs"; lanes.h "Lane tabs"): the lane offsets lowered device `d` plays — its module's lane
// count N and, per lane below N that has one, its offset (lane order) — and (FD.12) its spread. lanes 0: none — not a
// value block, no offset and no spread, not on a lane cable (its module: lanes.h laneTabsWidth), a literal (lower.h
// "Structural value blocks": the value is the patch's, one for all lanes), switched off or lowered in another patch.
struct LaneTabs {
  uint32_t lanes = 0;
  LaneShape shape;  // SL.1: the cable's lanes and kind (a lane's value goes to each of its channels)
  std::vector<std::pair<uint32_t, const DeviceValue*>> over;
  LaneSpread spread;  // FD.12 (on: its ends are runtime params)
};
LaneTabs laneTabsOf(const Callees* lib, const Plan* pl, const LDev& d) {
  if (lib == nullptr || lib->cables == nullptr || lib->cables->lanes.on.empty() || d.device == nullptr || d.callee == nullptr ||
      d.bypass || d.remote || !isValueDevice(*d.device))
    return {};
  const LaneSpread spread = laneSpread(*d.device);
  if (laneOffsetMask(*d.device) == 0 && !spread.on) return {};
  if (pl != nullptr && pl->isLiteral(d.device->id)) return {};
  const DeviceLoc l = findDevice(lib->cables->q, d.device->id);
  if (l.device == nullptr) return {};
  LaneShape shape = laneTabsOwner(lib->cables->lanes, l.list(), *l.device).shape();
  shape.lanes = static_cast<uint16_t>(std::min<uint32_t>(shape.lanes, kMaxLaneTabs));
  const uint32_t n = shape.lanes;
  if (shape.channels() <= graph::kWidthStereo) return {};
  LaneTabs t;
  t.shape = shape;
  for (uint32_t lane = 0; lane < n; ++lane)
    if (const DeviceValue* v = d.device->param(laneParamName(kValueParam, lane))) t.over.emplace_back(lane, v);
  t.spread = spread;
  if (!t.over.empty() || spread.on) t.lanes = n;
  return t;
}

// A lowered wire.
struct LWire {
  const Wire* wire = nullptr;
  WireId picked;  // BR25.A: a cable out of a folded mux block (planWires): the cable into the input it picks, whose width it has
  uint32_t fromNode = 0, fromDev = 0;  // plan node, index into its lowered devices
  uint32_t toNode = 0, toDev = 0;
  uint16_t fromPort = 0;               // the source callee's output (signature order: outs, then exports)
  uint16_t toPin = 0;                  // the target callee's input (signature order: ins, then params); a rack: its param
  NodeIndex paramNode = graph::kNone;  // the target param's declaration in its callee (kNone: a rack param, T4.8)
  bool delayed = false;
  bool reduce = false;                 // a voice source into a global target (or through a single-signal cable)
  WireReducer reducer = WireReducer::Sum;  // the reducer it reduces with (IG.1-2: the newest note for a notes cable)
  // TMM.10-fix2: a wire from track fromNode's note source (fromDev / fromPort unused): the voice terminal it reads.
  const NoteOutput* notes = nullptr;
  // TX.patching: the target is an input of its callee (toPin its signature index among the `in`s), not a param; the
  // source then keeps all its channels (on the same track: a stereo signal into a stereo input stays stereo).
  bool input = false;
  // TX.all-free: the source is its track's own signal (a wire from the source's main port that is not a main-path link:
  // the input, clips or sends the path starts from; fromDev / fromPort unused), and / or the target is the track's
  // mixer input (toDev / toPin unused; `input` is set: the mixer reads the path's end plus these wires).
  bool fromTrack = false;
  bool toMixer = false;
  bool toBus = false;  // BR17.K: a Send node's cable: summed into the return's input (its bus), not its mixer
  // DY.2 (SPEC §8 sidechain, §15): the target is a SIGNAL input of its callee (the signalInput branch: not a param, not
  // a `<param>_add` input, not a mixer). Across tracks such a wire is a sidechain (graph::WireKind::Sidechain:
  // latency-compensated, every channel); into a param it stays modulation (never delayed).
  bool signalIn = false;
  bool phase = false;  // TX.all-free-fix1: a notes cable into a phase input: the note's phase (phasor of its Hz)
  // BR.AL: a Depth wire from a PITCH source (wire_depth.h: a note's Hz): its term reads the source in cents first.
  bool pitch = false;
  // IG.1-2: a single-signal term into an instrument group's Out (from a member that runs once, a single-signal cable or
  // from outside): added once after the voices' sum, not per voice.
  bool outGlobal = false;
  // IG.1-2: a single-signal source (outside every context, or a member that runs once) into a block that runs per note:
  // broadcast to every voice — its value marked `shared` (Node::shared), so a free-running source behind it keeps one
  // instance instead of being made per voice (pq/graph/infer.h).
  bool broadcast = false;
  // AP.2b: the target is a note device's runtime param (lower.h "Note devices"): toNode is past the plan's nodes; the
  // source is exported as m<wire> (a bus the note stage reads one block late), nothing is wired at a target.
  bool toNoteStage = false;
  // RT.2 (lower.h "Audio In"): the target is track toNode's AUDIO IN (toDev / toPin unused; `input` set): the source is
  // exported as m<wire> with every channel (summed voices), an audio route (graph::WireKind::Audio, compensated) into the
  // recording track's `in m<wire>`. Not in WirePlan::into: the recording track's patch reads it from Plan::audioIn.
  bool toRecord = false;
};
// DY.2: a wire from another track into a signal input (lower.h "Sidechains"): graph::WireKind::Sidechain, every channel.
bool crossSidechain(const LWire& w) noexcept { return w.fromNode != w.toNode && w.signalIn && !w.toMixer; }

struct WirePlan {
  std::vector<LWire> wires;       // lowered, in id order
  std::vector<WireState> states;  // every wire of the project, in id order
  // IG.1-2: the remote placeholders (lower.h "Voice contexts"): a context block on track `home`'s path lowered in plan
  // node `host` — its output crosses as `export v<device>` → `in v<device>` (graph::WireKind::Audio).
  struct Remote {
    uint32_t host = 0, hostDev = 0;
    uint32_t home = 0, homeDev = 0;
  };
  std::vector<Remote> remotes;
  // EQ.3 (lower.h "Structural value blocks"): per target device id, the const inputs a stepped / constant value block's
  // wire sets (input name, the block's knob value): literals at the call, as settings are.
  std::unordered_map<uint32_t, std::vector<std::pair<std::string, double>>> constFeeds;
  // EQ.3: wires whose source was a mux block with a literal index, rewritten to start at the picked input's source (the
  // LWires point here; a deque: the addresses stay when the plan is moved).
  std::deque<Wire> folded;
  // MX.5 (lower.h "Aligned cables"): wire id → the top-level block whose aligned set it is in (per track: the key).
  std::unordered_map<uint32_t, uint32_t> align;
  std::unordered_set<uint32_t> alignChain;  // MX.5: top-level path blocks whose chain input is in their set
  // PF.6: per plan node, the indices into `wires` (ascending: id order) of the wires into it / out of it, so a track's
  // patch looks at its own wires only (not every wire of the project per track, per group, per param).
  std::vector<std::vector<uint32_t>> into, outOf;
  // PF.6: each callee's call signature, made once per lowering (not per device instance: it builds the callee's
  // adjacency). Keyed by the callee, which outlives the lowering's use of the plan.
  mutable std::unordered_map<const graph::Patch*, graph::SubcircuitRef> signatures;
  const graph::SubcircuitRef& signature(const graph::Patch& callee) const {
    auto it = signatures.find(&callee);
    if (it == signatures.end()) it = signatures.emplace(&callee, graph::subcircuitSignature(callee)).first;
    return it->second;
  }
  std::span<const uint32_t> wiresInto(uint32_t node) const noexcept {
    return node < into.size() ? std::span<const uint32_t>(into[node]) : std::span<const uint32_t>();
  }
  std::span<const uint32_t> wiresOutOf(uint32_t node) const noexcept {
    return node < outOf.size() ? std::span<const uint32_t>(outOf[node]) : std::span<const uint32_t>();
  }
};

// IG.1-2: the export a voice context's output crosses to its home's path under (a remote placeholder reads it).
std::string remotePortName(DeviceId d) { return "v" + std::to_string(d.value); }

// IG.1-2: an instrument group's block lowered here (its call is GroupNotes: In per voice, Out per voice, `y` its sum).
bool isContextGroup(const LDev& d) noexcept { return d.plays && isGroupDevice(*d.device); }

// EQ.3 (lower.h "Structural value blocks"): whether `d` is a stepped (a menu, a switch) or constant value block.
bool steppedOrConstant(const Device& d) noexcept {
  const dsp::Curve* c = isValueDevice(d) ? d.curve(kValueParam) : nullptr;
  return c != nullptr && (c->step > 0.0 || c->min == c->max);
}
// EQ.3: whether `input` is a `real const` input of atom block `d` (a structural input: the svf's mode, stages).
bool atomConstInput(const Device& d, std::string_view input) noexcept {
  if (!isAtomDevice(d)) return false;
  const auto id = graph::AtomRegistry::builtin().find(atomDeviceName(d));
  if (!id) return false;
  for (const graph::PortSpec& ps : graph::atomSignature(*id).inputs)
    if (ps.name == input) return ps.type.rate == graph::Rate::Const;
  return false;
}
// The value block's runtime value (its curve at its knob position, rounded to float as its param would be).
double valueBlockValue(const LDev& d) {
  const auto pp = realParamPin(*d.callee, kValueParam);
  return pp ? static_cast<double>(static_cast<float>(paramValue(*d.device, kValueParam, d.callee->paramDecl(pp->node)))) : 0.0;
}

// The cables by the device at one end (`end`), each device's own in the list's order: planWires asks once per group, and a walk
// of the whole list for each made a plan cost groups x cables. Sorted at the first question (no groups: none is asked).
class CablesAt {
public:
  using Entry = std::pair<uint32_t, const Wire*>;  // the device's id, the cable
  CablesAt(const WireList& wires, DeviceId Wire::*end) : wires_(wires), end_(end) {}
  std::span<const Entry> of(DeviceId d) {
    if (at_.empty() && !wires_.empty()) {
      at_.reserve(wires_.size());
      for (const Wire& w : wires_) at_.emplace_back((w.*end_).value, &w);
      std::stable_sort(at_.begin(), at_.end(), [](const Entry& a, const Entry& b) { return a.first < b.first; });
    }
    const auto lo = std::lower_bound(at_.begin(), at_.end(), d.value, [](const Entry& e, uint32_t id) { return e.first < id; });
    const auto hi = std::upper_bound(lo, at_.end(), d.value, [](uint32_t id, const Entry& e) { return id < e.first; });
    return {lo, hi};
  }

private:
  const WireList& wires_;
  DeviceId Wire::*end_;
  std::vector<Entry> at_;
};

// Decides how every wire is lowered (lower.h, "Modulation wires"): which are left out, which close a delay-free cycle
// (delayed) and which a loop the engine cannot run yet (refused: VoiceLoop).
WirePlan planWires(const Project& p, const Plan& pl, const std::vector<TrackDevs>& devs, PortDeps& deps,
                   const Callees* lib) {
  WirePlan wp;
  const WireList& wires = wiresOf(p);
  const auto nodes = static_cast<uint32_t>(pl.nodes.size());
  // Whether `sd` gives a signal per voice at output `port` (IG.1-2: an instrument group's In / Out per voice, its `y`
  // summed; SI.4: not the main output of a nested group whose Out is fed one signal, Callees::singleOut).
  auto voiceAt = [lib](const LDev& sd, uint32_t port) {
    if (isContextGroup(sd) && port != 0) return true;
    return sd.voice && !(port == 0 && lib != nullptr && lib->givesSingle(sd.device->id));
  };
  // Where each lowered device is (IG.1-2: its one instance; a remote placeholder is not one).
  std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> where;
  for (uint32_t n = 0; n < nodes; ++n)
    for (uint32_t k = 0; k < devs[n].size(); ++k)
      if (!devs[n][k].remote) where[devs[n][k].device->id.value] = {n, k};
  for (uint32_t n = 0; n < nodes; ++n)
    for (uint32_t k = 0; k < devs[n].size(); ++k)
      if (devs[n][k].remote)
        if (const auto it = where.find(devs[n][k].device->id.value); it != where.end())
          wp.remotes.push_back(WirePlan::Remote{it->second.first, it->second.second, n, k});
  const WireVec* audioIns = lib != nullptr && lib->cables != nullptr ? &lib->cables->audioIns : nullptr;  // RT.2
  if (wires.empty() && wp.remotes.empty() && (audioIns == nullptr || audioIns->empty())) return wp;
  auto isInstrumentNode = [&](uint32_t n) { return pl.nodes[n].kind == Kind::Midi && devs[n].voices; };
  // AP.2b: the wires into note devices' runtime params (note_devices.h NoteDissolve::params).
  const std::vector<WireId>* noteParams =
      lib != nullptr && lib->cables != nullptr && lib->cables->notes.any ? &lib->cables->notes.params : nullptr;
  // Signal points: per node its input and output, per device its signature inputs then outputs (a remote placeholder:
  // its output).
  std::vector<uint32_t> nodeBase(nodes);
  std::vector<std::vector<uint32_t>> devBase(nodes);
  auto insOf = [&](uint32_t n, uint32_t k) {
    const LDev& d = devs[n][k];
    return d.remote ? 0u : deps.of(*d.callee).ins;
  };
  auto outsOf = [&](uint32_t n, uint32_t k) {
    const LDev& d = devs[n][k];
    return d.remote ? 1u : static_cast<uint32_t>(deps.of(*d.callee).outs.size());
  };
  uint32_t points = 0;
  for (uint32_t n = 0; n < nodes; ++n) {
    nodeBase[n] = points;
    points += 2;
    for (uint32_t k = 0; k < devs[n].size(); ++k) {
      devBase[n].push_back(points);
      points += insOf(n, k) + outsOf(n, k);
    }
  }
  auto devIn = [&](uint32_t n, uint32_t k, uint32_t i) { return devBase[n][k] + i; };
  auto devOut = [&](uint32_t n, uint32_t k, uint32_t o) { return devBase[n][k] + insOf(n, k) + o; };
  std::vector<std::vector<uint32_t>> adj(points);
  // TMM.13-fix1 H3 / IG.1-2: which signal points run per voice (1: a device that runs per note — an instrument group's
  // member, an instrument group's In and Out —) and which once (0: everything else, an instrument
  // group's summed output `y` included).
  std::vector<uint8_t> voicePoint(points, 0);
  for (uint32_t n = 0; n < nodes; ++n)
    for (uint32_t k = 0; k < devs[n].size(); ++k) {
      const LDev& d = devs[n][k];
      if (d.voice) std::fill_n(voicePoint.begin() + devBase[n][k], insOf(n, k) + outsOf(n, k), uint8_t{1});
      if (isContextGroup(d)) {
        std::fill_n(voicePoint.begin() + devBase[n][k], insOf(n, k) + outsOf(n, k), uint8_t{1});
        voicePoint[devOut(n, k, 0)] = 0;  // y: the voices summed
      }
    }
  for (uint32_t n = 0; n < nodes; ++n) {
    const TrackDevs& td = devs[n];
    for (uint32_t k = 0; k < td.size(); ++k) {  // inside each device
      const LDev& d = td[k];
      if (d.remote) continue;
      const PortDeps::Matrix& m = deps.of(*d.callee);
      for (uint32_t o = 0; o < m.outs.size(); ++o)
        for (uint32_t i = 0; i < m.ins; ++i)
          if (m.dep(o, i)) adj[devIn(n, k, i)].push_back(devOut(n, k, o));
      // FD.5 (lower.h "Lane mask"): a masked module passes the lanes it does not process straight from its main input
      // to its main output, whatever its inside delays.
      if (laneMaskOf(lib, d).lanes != 0 && !m.outs.empty() && !m.dep(0, audioInIndex(*d.callee)))
        adj[devIn(n, k, audioInIndex(*d.callee))].push_back(devOut(n, k, 0));
    }
    // The chain: the track's input → each effect's audio input → its first out → … → the track's output (as buildPatch
    // wires it); a voice context's block ignores the signal so far.
    auto flow = [&](std::span<const uint32_t> list, uint32_t x) -> uint32_t {
      for (const uint32_t k : list) {
        const LDev& d = td[k];
        if (d.remote || d.plays) {  // IG.1-2: a voice context's output (here or imported)
          x = devOut(n, k, 0);
          continue;
        }
        const uint32_t in = d.notesIn ? graph::kNone : audioInIndex(*d.callee);  // (the newest note: no signal point)
        if (x != graph::kNone && in != graph::kNone) adj[x].push_back(devIn(n, k, in));
        x = deps.of(*d.callee).outs.empty() ? graph::kNone : devOut(n, k, 0);
      }
      return x;
    };
    // A MIDI track's chain starts at its notes, an audio track's at its clip player (T5.3): neither reads `in`.
    const bool ownSource = pl.nodes[n].kind == Kind::Midi || pl.nodes[n].kind == Kind::Audio;
    const uint32_t x = flow(std::span<const uint32_t>(td.top), ownSource ? graph::kNone : nodeBase[n]);
    if (x != graph::kNone && td.complete) adj[x].push_back(nodeBase[n] + 1);  // TX.all-free: a broken path: not
    if (pl.dest[n] != graph::kNone) adj[nodeBase[n] + 1].push_back(nodeBase[pl.dest[n]]);
  }
  for (const SendLink& l : pl.sends)
    if (!l.delayed) adj[nodeBase[l.from] + 1].push_back(nodeBase[l.to]);
  // Track-level graph (routing, every send, cross-track wires and remote contexts): a cross-track wire must not close a
  // cycle through two instrument tracks (one voice table per unit, Q84: IG.3).
  std::vector<std::vector<uint32_t>> tadj(nodes);
  for (uint32_t n = 0; n < nodes; ++n)
    if (pl.dest[n] != graph::kNone) tadj[n].push_back(pl.dest[n]);
  for (const SendLink& l : pl.sends) tadj[l.from].push_back(l.to);
  for (const WirePlan::Remote& r : wp.remotes) {  // IG.1-2: the context's output → its placeholder on its home's path
    adj[devOut(r.host, r.hostDev, 0)].push_back(devOut(r.home, r.homeDev, 0));
    if (r.host != r.home) tadj[r.host].push_back(r.home);
  }
  // PF.6: what a point reaches, marked with a generation (no clearing of every point per wire); `stopAt`: stop once
  // that point is reached (the marks are then partial: only "reached stopAt" is known).
  struct Marks {
    std::vector<uint32_t> m;
    uint32_t gen = 0;
    void reset(size_t n) {
      if (m.size() != n || ++gen == 0) {
        m.assign(n, 0);
        gen = 1;
      }
    }
    bool operator[](size_t i) const noexcept { return m[i] == gen; }
  };
  Marks seen;
  std::vector<uint32_t> stack;
  auto reach = [&](const std::vector<std::vector<uint32_t>>& g, uint32_t from, Marks& mark, uint32_t stopAt = graph::kNone) {
    mark.reset(g.size());
    stack.assign(1, from);
    mark.m[from] = mark.gen;
    if (from == stopAt) return true;
    while (!stack.empty()) {
      const uint32_t v = stack.back();
      stack.pop_back();
      for (uint32_t w : g[v])
        if (mark.m[w] != mark.gen) {
          mark.m[w] = mark.gen;
          if (w == stopAt) return true;
          stack.push_back(w);
        }
    }
    return false;
  };
  // TMM.10-fix2: the plan node of each track (a note source's wires start at their track's node).
  std::unordered_map<uint32_t, uint32_t> nodeOfTrack;
  for (uint32_t n = 0; n < nodes; ++n)
    if (pl.nodes[n].track != nullptr) nodeOfTrack.emplace(pl.nodes[n].track->id.value, n);
  Marks fwd, back;
  // Whether a wire from plan node `from` to plan node `to` would close a track cycle through two instrument tracks (the
  // partition could not run it: one voice table per unit, Q84; per-sample voices across two contexts are IG.3).
  auto twoInstruments = [&](uint32_t from, uint32_t to) {
    reach(tadj, to, fwd);
    if (!fwd[from]) return false;  // no track cycle forms
    std::vector<std::vector<uint32_t>> rev(nodes);
    for (uint32_t v = 0; v < nodes; ++v)
      for (uint32_t x : tadj[v]) rev[x].push_back(v);
    reach(rev, from, back);
    uint32_t instruments = 0;
    for (uint32_t v = 0; v < nodes; ++v)
      if ((fwd[v] && back[v]) || v == from || v == to) instruments += isInstrumentNode(v) ? 1u : 0u;
    return instruments > 1;
  };
  // TMM.13-fix1 H3 / IG.1-2: whether the delay-free loop a wire from signal point `from` to `to` closes (`seen`: what
  // `to` reaches) passes both per-voice and single-signal points — it crosses a voice sum (an instrument group's Out, a
  // single-signal cable, a cable leaving the group) and comes back into the voices. Its z1 would need every voice group
  // and the single-signal part to alternate per sample: IG.3 (the fused per-sample region). Until then the wire is
  // refused (VoiceLoop; the status line and the views name it), and the rest plays.
  auto voiceLoop = [&](uint32_t from, uint32_t to) {
    bool voice = false, global = false;
    auto mark = [&](uint32_t v) {
      voice = voice || voicePoint[v] == 1;
      global = global || voicePoint[v] == 0;
    };
    mark(to);
    mark(from);
    if (!(voice && global)) {  // the points on the loop: reached from `to`, reaching `from`
      std::vector<std::vector<uint32_t>> rev(points);
      for (uint32_t v = 0; v < points; ++v)
        for (uint32_t x : adj[v]) rev[x].push_back(v);
      reach(rev, from, back);
      for (uint32_t v = 0; v < points && !(voice && global); ++v)
        if (seen[v] && back[v]) mark(v);
    }
    return voice && global;
  };
  auto refuse = [&](WireState st) {
    st.status = WireStatus::Refused;
    st.reason = WireRefusal::VoiceLoop;
    wp.states.push_back(st);
  };
  const VoiceContexts* ctxs = lib != nullptr ? lib->contexts : nullptr;
  auto ctxOf = [&](DeviceId d) -> const VoiceContext* { return ctxs != nullptr ? ctxs->of(d) : nullptr; };
  // TX.groups-fix1: chain links (Wire::chain: a grouped series' links) are planned before every other wire, as a chain's
  // own links are (they are in `adj` already): a loop through a grouped series keeps its delay on the wire that had it.
  // The result is in id order again (below).
  // SL.3 (lower.h "Replicated groups"): the helper cables of a replicated group (its picks and packs) are taken with
  // the chain links — they are never the cable that closes a loop —, and a lane instance's copy of a cable where the
  // cable it copies is: in every instance the loop's delay is on the cable the plain module has it on.
  const LaneReplicas* reps = lib != nullptr && lib->cables != nullptr && lib->cables->replicas.any() ? &lib->cables->replicas : nullptr;
  auto first = [&](const Wire& w) { return w.chain || (reps != nullptr && reps->helper(w.id.value)); };
  std::vector<const Wire*> order;
  order.reserve(wires.size());
  for (const Wire& w : wires)
    if (first(w)) order.push_back(&w);
  const bool anyChain = !order.empty();
  const size_t rest = order.size();
  for (const Wire& w : wires)
    if (!first(w)) order.push_back(&w);
  if (reps != nullptr)
    std::stable_sort(order.begin() + static_cast<std::ptrdiff_t>(rest), order.end(), [&](const Wire* a, const Wire* b) {
      return reps->original(a->id.value) < reps->original(b->id.value);
    });
  // EQ.3 (lower.h "Structural value blocks"): a mux block whose `index` is one wire from a literal value block and whose
  // picked input is one wire lowers as that wire: every wire out of it starts at the picked input's source instead (the
  // mux block stays, unread). Each branch keeps its own width (a stereo In and a mono channel, the EQ's matrix), which
  // the optimiser's fold of a typed mux cannot give.
  // ZERO PRODUCT: so does a mul block with one plain wire from an off-at-zero block at 0 into `a` or `b`: as that 0.
  std::unordered_map<uint32_t, const Wire*> muxPicked;  // mux / mul block id → the wire into its picked input
  std::unordered_set<uint32_t> zeroMuls;                // (the mul blocks of it)
  {
    struct MuxIns {
      const Wire* at[3] = {nullptr, nullptr, nullptr};  // index, in0, in1
      uint8_t count[3] = {0, 0, 0};
    };
    std::unordered_map<uint32_t, MuxIns> muxes;
    auto lowered = [&](DeviceId id) -> const LDev* {
      const auto it = where.find(id.value);
      return it == where.end() ? nullptr : &devs[it->second.first][it->second.second];
    };
    for (const Wire& w : wires) {
      if (w.toMixer() || w.fromNoteSource()) continue;
      const LDev* t = lowered(w.to);
      if (t == nullptr || t->bypass || !isAtomDevice(*t->device)) continue;
      const std::string_view atom = atomDeviceName(*t->device);
      if (atom == "mul" && (w.param == "a" || w.param == "b")) {
        MuxIns& m = muxes[w.to.value];
        const int slot = w.param == "a" ? 1 : 2;
        m.at[slot] = &w;
        ++m.count[slot];
        zeroMuls.insert(w.to.value);
        continue;
      }
      if (atom != "mux") continue;
      const int slot = w.param == "index" ? 0 : w.param == "in0" ? 1 : w.param == "in1" ? 2 : -1;
      if (slot < 0) continue;
      MuxIns& m = muxes[w.to.value];
      m.at[slot] = &w;
      ++m.count[slot];
    }
    for (const auto& [mux, m] : muxes) {
      if (zeroMuls.count(mux) != 0) {
        for (int slot = 1; slot <= 2; ++slot) {
          if (m.count[slot] != 1 || m.at[slot]->depth() || m.at[slot]->port != kValueOutput) continue;
          const LDev* v = lowered(m.at[slot]->from);
          if (v == nullptr || v->bypass || !offAtZeroNow(*v->device) || !pl.isLiteral(v->device->id)) continue;
          muxPicked.emplace(mux, m.at[slot]);
          break;
        }
        continue;
      }
      if (m.count[0] != 1) continue;
      const LDev* v = lowered(m.at[0]->from);
      if (v == nullptr || v->bypass || !isValueDevice(*v->device) || m.at[0]->port != kValueOutput ||
          !pl.isLiteral(v->device->id))
        continue;
      const float idx = static_cast<float>(valueBlockValue(*v));
      const int pick = std::isnan(idx) || std::floor(idx) <= 0.0f ? 0 : 1;
      if (m.count[1 + pick] == 1) muxPicked.emplace(mux, m.at[1 + pick]);
    }
  }
  // NZ.1 (lower.h "Groups"): a FREE group (off its track's path, no voice context playing it) whose main input no wire
  // reaches — or only wires from the In of a group that is itself unfed — carries no signal at its In: a wire from that In into a native engine's input is
  // inactive, so the input reads its own default (a free Noise module's clock: unwired; a free Envelope module's `in`:
  // 1, the envelope itself), as a free engine's inputs do. Memoised per group (nesting depth bounded).
  // MD.2 (bug report 2026-12-05_14-49-46): what a nested group's main input MEANS when an instrument group's In feeds it —
  // the meaning of what the group's own In reaches inside it: an atom block's input (GU.4: the Phase Accumulator's
  // hz + freq) or a native engine's input that reads a frequency gives the note's frequency, one that reads a phase its
  // phase; anything else (an Envelope module's `in`, a VCA's signal) nothing, so that input keeps its default — the
  // Envelope module is its envelope (0 … 1), not the note's Hz times it. Nested groups are followed.
  // MD.5: memoised per group (it was a scan of every wire per call, per In wire and again from `meaningless`).
  // BR20.A (tickets 2026-12-20_13-23-44, 13-29-22): a cable from a group's In to its OWN Out (a pass-through: Math's X,
  // `y = x`) means what the group's output reaches outside it (outReads: its out-wires, followed the same way — an atom
  // block's input, a meta input's `reads`, a nested group's main input, or its parent's Out in turn), at any depth.
  CablesAt outOf(wires, &Wire::from), into(wires, &Wire::to);
  std::unordered_map<uint32_t, meta::Reads> readsMemo, outMemo;
  std::function<meta::Reads(DeviceId, uint32_t)> groupReads, outReads;
  // What the target of cable `w` (from a group's In, or from a pass-through group's output) makes of a note's signal.
  auto reachedReads = [&](const Wire& w, uint32_t depth) -> meta::Reads {
    if (w.toMixer()) return meta::Reads::Signal;
    const auto at = where.find(w.to.value);
    if (at == where.end()) return meta::Reads::Signal;
    const Device& t = *devs[at->second.first][at->second.second].device;
    if (isAtomDevice(t)) return meta::Reads::Frequency;
    if (isGroupDevice(t)) {
      if (depth >= kMaxGroupDepth) return meta::Reads::Signal;
      if (w.param == kMainPort || w.param == "x") return groupReads(w.to, depth + 1);
      if (w.param == kGroupOutPort) return outReads(w.to, depth + 1);  // BR20.A: into a group's Out terminal
      return meta::Reads::Signal;
    }
    if (isMetaDevice(t))
      if (const meta::Type* mt = meta::findType(metaDeviceType(t)))
        if (const int32_t i = mt->inputIndex(w.param); i >= 0) return mt->inputs[static_cast<size_t>(i)].reads;
    return meta::Reads::Signal;
  };
  // The strongest meaning among the cables out of `g` whose port `pick` selects: a frequency wins, then a phase.
  auto strongest = [&](DeviceId g, auto&& pick, uint32_t depth) {
    bool phase = false;
    for (const auto& [id, w] : outOf.of(g)) {
      if (w->fromNoteSource() || !pick(w->port)) continue;
      const meta::Reads r = reachedReads(*w, depth);
      if (r == meta::Reads::Frequency) return meta::Reads::Frequency;
      phase = phase || r == meta::Reads::Phase;
    }
    return phase ? meta::Reads::Phase : meta::Reads::Signal;
  };
  groupReads = [&](DeviceId g, uint32_t depth) -> meta::Reads {
    if (const auto it = readsMemo.find(g.value); it != readsMemo.end()) return it->second;
    const meta::Reads out = strongest(g, [](std::string_view port) { return port == kGroupInPort; }, depth);
    readsMemo.emplace(g.value, out);
    return out;
  };
  // BR22.H: nothing inside group `g` listens to its In (a Drum Sampler's pad → its Sampler, which plays its notes by
  // itself; through nested groups): a cable from the notes' In into it loses nothing, so it is not marked.
  std::function<bool(DeviceId, uint32_t)> deafIn = [&](DeviceId g, uint32_t depth) -> bool {
    for (const auto& [id, cable] : outOf.of(g)) {
      const Wire& w = *cable;
      if (w.fromNoteSource() || w.port != kGroupInPort) continue;
      const auto at = w.toMixer() || depth >= kMaxGroupDepth ? where.end() : where.find(w.to.value);
      if (at == where.end() || !isGroupDevice(*devs[at->second.first][at->second.second].device) ||
          (w.param != kMainPort && w.param != "x") || !deafIn(w.to, depth + 1))
        return false;
    }
    return true;
  };
  // (planned wires name a group's main output by its patch's `y`; a document wire may still say kMainPort)
  outReads = [&](DeviceId g, uint32_t depth) -> meta::Reads {
    if (const auto it = outMemo.find(g.value); it != outMemo.end()) return it->second;
    outMemo.emplace(g.value, meta::Reads::Signal);  // (a loop of pass-throughs means nothing)
    const meta::Reads out =
        strongest(g, [](std::string_view port) { return port == kMainPort || port == "y"; }, depth);
    outMemo[g.value] = out;
    return out;
  };
  // MD.5 (audit #10): what the In terminal of a NESTED group carries when notes feed it — the note's frequency or its
  // phase (groupReads of that group, handed down from an instrument group's In, through nested groups) — else Signal:
  // an ordinary signal, or nothing known. Only when every cable into the group's main input comes from such an In. A
  // cable out of that In into something of another meaning (an Envelope module's `in`, a VCA's signal beside an atom
  // block that reads the frequency) then carries nothing, as it would straight from the instrument's In: each cable is
  // resolved by what IT reaches, not the group as a whole.
  std::unordered_map<uint32_t, meta::Reads> carriedMemo;
  std::function<meta::Reads(DeviceId, uint32_t)> noteCarried = [&](DeviceId g, uint32_t depth) -> meta::Reads {
    if (const auto it = carriedMemo.find(g.value); it != carriedMemo.end()) return it->second;
    meta::Reads out = meta::Reads::Signal;
    bool any = false, all = true;
    if (depth < kMaxGroupDepth)
      for (const auto& [id, cable] : into.of(g)) {
        const Wire& w = *cable;
        if (w.toMixer() || (w.param != kMainPort && w.param != "x")) continue;
        const auto at = w.fromNoteSource() || w.port != kGroupInPort ? where.end() : where.find(w.from.value);
        const LDev* src = at == where.end() ? nullptr : &devs[at->second.first][at->second.second];
        meta::Reads c = meta::Reads::Signal;
        if (src != nullptr && src->callee == &groupNotesPatch()) c = groupReads(g, 0);
        else if (src != nullptr && isGroupDevice(*src->device) && noteCarried(w.from, depth + 1) == groupReads(g, 0)) c = groupReads(g, 0);
        else if (src != nullptr && isGroupDevice(*src->device) && noteCarried(w.from, depth + 1) != meta::Reads::Signal) continue;  // carries nothing
        else all = false;
        if (c != meta::Reads::Signal) out = c, any = true;
      }
    if (!any || !all) out = meta::Reads::Signal;
    carriedMemo.emplace(g.value, out);
    return out;
  };
  // Whether wire `w` (into a group's main input) is one from an instrument group's In (or a nested In carrying its
  // note signal) that gives the group nothing.
  auto meaningless = [&](const Wire& w, DeviceId g) {
    if (w.fromNoteSource() || w.port != kGroupInPort) return false;
    const auto at = where.find(w.from.value);
    if (at == where.end()) return false;
    const LDev& src = devs[at->second.first][at->second.second];
    const meta::Reads r = groupReads(g, 0);
    if (src.callee == &groupNotesPatch()) return r != meta::Reads::Frequency && r != meta::Reads::Phase;
    // MD.5: or from a nested group's In that carries the note's Hz / phase for another reader.
    const meta::Reads c = isGroupDevice(*src.device) ? noteCarried(w.from, 0) : meta::Reads::Signal;
    return c != meta::Reads::Signal && r != c;
  };
  std::unordered_map<uint32_t, bool> unfedMemo;
  std::function<bool(DeviceId, uint32_t)> unfedGroup = [&](DeviceId g, uint32_t depth) -> bool {
    if (const auto it = unfedMemo.find(g.value); it != unfedMemo.end()) return it->second;
    // Only a FREE group (off its track's path: nothing reaches its `x` but wires) that no voice context plays: a group on
    // the path is fed by the path, an instrument group by its notes, whether a wire into its main input exists or not.
    const auto self = where.find(g.value);
    const LDev* gd = self == where.end() ? nullptr : &devs[self->second.first][self->second.second];
    // A group that is a stage of a series (its own track's or a group's: chainStages) is fed by what reaches that stage.
    const ChainStage* stage = gd != nullptr && lib != nullptr ? lib->stageOf(*gd->device) : nullptr;
    bool unfed = depth < 64 && gd != nullptr && gd->offPath && !gd->plays && !gd->remote && !gd->hosted &&
                 (stage == nullptr || stage->in == ChainSignal::None);
    for (const auto& [id, cable] : into.of(g)) {
      if (!unfed) break;
      const Wire& w = *cable;
      // (planned wires name a group's main input by its patch's `x`; a document wire may still say kMainPort)
      if (w.toMixer() || (w.param != kMainPort && w.param != "x")) continue;
      const auto at = w.fromNoteSource() ? where.end() : where.find(w.from.value);
      const LDev* src = at == where.end() ? nullptr : &devs[at->second.first][at->second.second];
      const bool fromUnfedIn = src != nullptr && isGroupDevice(*src->device) && w.port == kGroupInPort &&
                               (meaningless(w, g) || unfedGroup(w.from, depth + 1));  // MD.2: or a note's nothing
      if (!fromUnfedIn) unfed = false;
    }
    unfedMemo.emplace(g.value, unfed);
    return unfed;
  };
  for (const Wire* wp0 : order) {
    WireId picked;
    if (!muxPicked.empty() && !wp0->fromNoteSource() && wp0->port == "out" && muxPicked.count(wp0->from.value) != 0) {
      Wire f = *wp0;
      for (size_t hops = 0; hops <= muxPicked.size(); ++hops) {
        const auto it = muxPicked.find(f.from.value);
        if (it == muxPicked.end() || f.fromNoteSource() || f.port != "out") break;
        if (f.depth() && zeroMuls.count(f.from.value) != 0) break;  // (a depth cable reads its source's range: the product's)
        f.from = it->second->from;
        f.port = it->second->port;
        f.noteSource = it->second->noteSource;
        picked = it->second->id;
      }
      wp.folded.push_back(std::move(f));
      wp0 = &wp.folded.back();
    }
    const Wire& w = *wp0;
    WireState st{w.id, WireStatus::Lowered};
    const auto b = w.toMixer() ? where.end() : where.find(w.to.value);
    std::pair<uint32_t, uint32_t> tgt{graph::kNone, graph::kNone};
    if (b != where.end()) tgt = b->second;
    LWire lw;
    lw.wire = &w;
    lw.picked = picked;
    lw.reducer = w.reducer;
    // BR.AL: wire_depth.h's pitch sources (Cables::ranges: `p` may be the plan's copy without its main-path links).
    if (w.depth() && lib != nullptr && lib->cables != nullptr)
      if (const auto r = lib->cables->ranges.find(w.id.value); r != lib->cables->ranges.end()) lw.pitch = r->second.pitch;
    auto inactive = [&] {
      st.status = WireStatus::Inactive;
      wp.states.push_back(st);
    };
    // MX.5 (model.h Wire::normal): a normal delivers only while no other cable reaches its input; a cable from an
    // unfed group's In (NZ.1, above) or one that gives its group nothing (MD.2) carries nothing and does not count.
    if (w.normal && !w.toMixer()) {
      const auto tw = where.find(w.to.value);
      const bool toGroup = tw != where.end() && isGroupDevice(*devs[tw->second.first][tw->second.second].device);
      auto mainName = [](std::string_view q) { return q == kMainPort || q == "x"; };
      bool overridden = false;
      for (const auto& [id, cable] : into.of(w.to)) {
        const Wire& o = *cable;
        if (o.normal || o.toMixer() || o.toRecordInput()) continue;
        if (!(o.param == w.param || (toGroup && mainName(o.param) && mainName(w.param)))) continue;
        if (!o.fromNoteSource() && !o.fromMixerOut()) {
          const auto at = where.find(o.from.value);
          if (at == where.end()) continue;  // its source is not lowered: it delivers nothing
          const LDev& src = devs[at->second.first][at->second.second];
          if (isGroupDevice(*src.device) && o.port == kGroupInPort &&
              ((toGroup && meaningless(o, w.to)) || unfedGroup(o.from, 0)))
            continue;
        }
        overridden = true;
        break;
      }
      if (overridden) {
        inactive();
        continue;
      }
    }
    const VoiceContext* tctx = w.toMixer() ? nullptr : ctxOf(w.to);
    // AP.2b (lower.h "Note devices"): a cable into a note device's runtime param. The device is not in the graph: the
    // source's first channel (reduced over voices) is exported as m<wire> on its own track, a bus whose last value
    // the note stage adds to the param at its next block start (one block late: it never closes a cycle).
    if (noteParams != nullptr && !w.toMixer() && std::binary_search(noteParams->begin(), noteParams->end(), w.id)) {
      auto invalid = [&] {
        st.status = WireStatus::Invalid;
        wp.states.push_back(st);
      };
      const auto a = w.fromNoteSource() ? nodeOfTrack.find(w.noteSource.value) : nodeOfTrack.end();
      if (w.fromNoteSource() && a == nodeOfTrack.end()) {
        inactive();
        continue;
      }
      if (w.fromNoteSource() && w.port.empty()) {  // the track's own signal
        lw.fromTrack = true;
        lw.fromNode = a->second;
        lw.fromDev = graph::kNone;
      } else if (w.fromNoteSource()) {  // a note output: the newest voice's (the wire's reducer)
        if (pl.nodes[a->second].kind != Kind::Midi || !devs[a->second].voices) {
          inactive();
          continue;
        }
        lw.notes = findNoteOutput(w.port);
        if (lw.notes == nullptr) {
          invalid();
          continue;
        }
        lw.fromNode = a->second;
        lw.fromDev = graph::kNone;
        lw.reduce = true;
      } else {
        const auto f = where.find(w.from.value);
        if (f == where.end()) {
          inactive();
          continue;
        }
        std::tie(lw.fromNode, lw.fromDev) = f->second;
        const LDev& sd = devs[lw.fromNode][lw.fromDev];
        const uint32_t sp = signalOutput(*sd.callee, w.port);
        if (sp == graph::kNone || (sd.bypass && sp != 0)) {
          invalid();
          continue;
        }
        lw.fromPort = static_cast<uint16_t>(sp);
        lw.reduce = voiceAt(sd, sp);
      }
      lw.toNode = nodes;
      lw.toDev = graph::kNone;
      lw.toNoteStage = true;
      wp.states.push_back(st);
      wp.wires.push_back(lw);
      continue;
    }
    if (w.fromNoteSource() && w.port.empty()) {
      // TX.all-free: the track's own signal (not a link of its main path): into a block or the mixer of a track.
      const auto a = nodeOfTrack.find(w.noteSource.value);
      const uint32_t target = w.toMixer() ? (nodeOfTrack.count(w.mixer.value) ? nodeOfTrack.at(w.mixer.value) : graph::kNone)
                                          : (b != where.end() ? b->second.first : graph::kNone);
      // TX.all-free-fix1: another track's mixer takes a track's own signal too (a send-like route; not its notes). DY.2:
      // so does another track's block (its "Pre FX" signal: a sidechain into an input, modulation into a param).
      const bool otherMixer = w.toMixer() && a != nodeOfTrack.end() && target != graph::kNone && target != a->second;
      const bool midi = a != nodeOfTrack.end() && pl.nodes[a->second].kind == Kind::Midi;
      if (a == nodeOfTrack.end() || target == graph::kNone) {
        inactive();
        continue;
      }
      if (midi && !otherMixer) {
        // IG.1-2: a NOTES CABLE. Into a voice context's block: its feed plays it (Lowered, nothing to wire), any other
        // notes into it are not played. Into a member of a context with this source: per note (a meta module's input
        // reads the note's signal of its meaning). Anything else outside every context
        // reads the newest note.
        if (w.toMixer()) {
          inactive();
          continue;
        }
        const LDev& dd = devs[tgt.first][tgt.second];
        if (tctx != nullptr && tctx->block == dd.device) {
          if (tctx->source == w.noteSource && (tctx->feed == w.id || (!tctx->feed.valid() && tctx->home->id == w.noteSource)))
            wp.states.push_back(st);
          else
            inactive();
          continue;
        }
        const bool member = tctx != nullptr;
        if (member && tctx->source != w.noteSource) {
          inactive();
          continue;
        }
        const meta::Type* type = !dd.bypass && isMetaDevice(*dd.device) ? meta::findType(metaDeviceType(*dd.device)) : nullptr;
        const int32_t in = type != nullptr ? type->inputIndex(w.param) : -1;
        if (in < 0 || !devs[a->second].voices) {
          inactive();
          continue;
        }
        const meta::Reads reads = type->inputs[static_cast<size_t>(in)].reads;
        lw.fromNode = a->second;
        lw.fromDev = graph::kNone;
        if (reads == meta::Reads::Frequency || reads == meta::Reads::Phase) {
          lw.notes = findNoteOutput("hz");
          lw.phase = reads == meta::Reads::Phase;
        } else if (dd.voice) {
          wp.states.push_back(st);  // per note: the input's own default is the note's (Lowered; nothing to wire)
          continue;
        } else if (reads == meta::Reads::Gate) {
          lw.notes = findNoteOutput("gate");  // outside: the newest note's gate
        } else {
          inactive();
          continue;
        }
        if (!dd.voice) lw.reducer = WireReducer::Last;  // outside every context: the newest note
      } else {
        lw.fromTrack = true;
        lw.fromNode = a->second;
        lw.fromDev = graph::kNone;
      }
    } else if (w.fromNoteSource()) {
      // TMM.10-fix2: the source is a MIDI track's note output: it plays while the track plays voices.
      const auto a = nodeOfTrack.find(w.noteSource.value);
      if (a == nodeOfTrack.end() || (!w.toMixer() && b == where.end()) || pl.nodes[a->second].kind != Kind::Midi ||
          !devs[a->second].voices) {
        inactive();
        continue;
      }
      lw.fromNode = a->second;
      lw.fromDev = graph::kNone;
      lw.notes = findNoteOutput(w.port);
    } else {
      const auto a = where.find(w.from.value);
      if (a == where.end() || (!w.toMixer() && b == where.end())) {
        inactive();
        continue;
      }
      std::tie(lw.fromNode, lw.fromDev) = a->second;
    }
    // Whether the source runs per voice at this port (IG.1-2: an instrument group's In / Out per voice, its `y` summed).
    auto voiceSourceAt = [&](uint16_t port) {
      if (lw.notes != nullptr) return true;
      if (lw.fromTrack) return false;
      const LDev& sd = devs[lw.fromNode][lw.fromDev];
      return voiceAt(sd, port);
    };
    if (w.toMixer()) {
      // TX.all-free: into the track's mixer input (from a block of that track, or its own signal): summed after the
      // main path's end (buildPatch), global (a voice source goes through the wire's reducer).
      const auto t = nodeOfTrack.find(w.mixer.value);
      if (t == nodeOfTrack.end()) {
        inactive();
        continue;
      }
      if (lw.notes != nullptr) {
        inactive();
        continue;
      }
      lw.toNode = t->second;
      lw.toDev = graph::kNone;
      lw.toMixer = lw.input = true;
      // BR17.K: a Send node's cable into its bus: a return's input (its source), from another track only (a return
      // feeding its own input is a loop inside one patch: refused).
      lw.toBus = w.bus;
      if (lw.toBus && (pl.nodes[lw.toNode].kind != Kind::Return || lw.fromNode == lw.toNode)) {
        if (pl.nodes[lw.toNode].kind != Kind::Return) inactive();
        else refuse(st);
        continue;
      }
      uint32_t sourcePort = 0;
      if (!lw.fromTrack) {
        const LDev& sd = devs[lw.fromNode][lw.fromDev];
        sourcePort = signalOutput(*sd.callee, w.port);
        if (sourcePort != graph::kNone && sd.bypass && sourcePort != 0) sourcePort = graph::kNone;
      }
      if (sourcePort == graph::kNone) {
        st.status = WireStatus::Invalid;
        wp.states.push_back(st);
        continue;
      }
      lw.fromPort = static_cast<uint16_t>(sourcePort);
      lw.reduce = voiceSourceAt(lw.fromPort);
      const uint32_t from = lw.fromTrack ? nodeBase[lw.fromNode] : devOut(lw.fromNode, lw.fromDev, lw.fromPort);
      const uint32_t to = nodeBase[lw.toNode] + (lw.toBus ? 0 : 1);  // BR17.K: a bus cable: the return's source
      if (lw.fromNode != lw.toNode) {
        // TX.all-free-fix1 / TX.cross-track: into ANOTHER track's mixer, a send-like route; one that closes a cycle
        // between tracks is planned like every cross-track wire (z⁻¹ per sample, refused through two instruments).
        if (twoInstruments(lw.fromNode, lw.toNode)) {
          refuse(st);
          continue;
        }
        tadj[lw.fromNode].push_back(lw.toNode);
      }
      lw.delayed = reach(adj, to, seen, from);
      if (lw.delayed) {
        reach(adj, to, seen);  // (voiceLoop reads all `to` reaches)
        if (voiceLoop(from, to)) {
          refuse(st);
          continue;
        }
        st.status = WireStatus::Delayed;
      } else {
        adj[from].push_back(to);
      }
      wp.states.push_back(st);
      wp.wires.push_back(lw);
      continue;
    }
    std::tie(lw.toNode, lw.toDev) = tgt;
    const LDev& dd = devs[lw.toNode][lw.toDev];
    // The source: an output of its callee (TX.patching: an `out` as well as an export; its signature index: outs first;
    // TX.bool-real: a bool output too, as its 0 / 1) or a note output; the target: a real param or (TX.patching) a non-const real input
    // of the callee.
    uint32_t sourcePort = graph::kNone;
    if (lw.fromTrack) {
      sourcePort = 0;  // TX.all-free: the track's own signal
    } else if (w.fromNoteSource()) {
      if (lw.notes != nullptr) sourcePort = 0;  // an unknown note output: Invalid
    } else {
      sourcePort = signalOutput(*devs[lw.fromNode][lw.fromDev].callee, w.port);
    }
    uint32_t pin = graph::kNone, point = graph::kNone;
    if (const uint32_t units = !addsAfterLaw(w, *dd.device) ? graph::kNone : signalInput(*dd.callee, w.param + "_add");
               units != graph::kNone && realParamPin(*dd.callee, w.param)) {
      // TX.patching: a param whose patch adds its wires after its own law (an input `<param>_add` in its text): the
      // wire goes there, the param stays the knob (param rate).
      pin = point = units;
      lw.input = true;
    } else if (const std::optional<ParamPin> pp = realParamPin(*dd.callee, w.param)) {
      pin = pp->pin;
      point = pp->pin;
      lw.paramNode = pp->node;
    } else if (const uint32_t in = signalInput(*dd.callee, w.param); in != graph::kNone) {
      pin = point = in;
      lw.input = lw.signalIn = true;
    }
    // MD.1: a Depth wire that reaches an input adds raw there (an input has no knob: model.h "Modulation wires").
    // TX.groups-fix1: a switched-off free device passing its chain input on (LDev::bypass) has only those two ports; a
    // wire to or from any other of its ports waits until it plays again.
    if ((dd.bypass && pin == graph::kNone) ||
        (!w.fromNoteSource() && devs[lw.fromNode][lw.fromDev].bypass && sourcePort == graph::kNone)) {
      st.status = WireStatus::Inactive;
      wp.states.push_back(st);
      continue;
    }
    // TX.groups-fix1: the In terminal of an instrument group (GroupNotes) gives the input it reaches the note's signal of
    // that input's meaning (meta::Reads, as a chain input at the note source reads it): a frequency the note's Hz
    // (`input`), a phase its phase (`phase`). An input of no such meaning (a signal, a stock effect's input) gets nothing
    // from the notes: the wire is inactive. BR.AL: a knob (a real param) gets the note's Hz (keytracking).
    // GU.4: an atom block's input has no meaning of its own: it gets the In terminal's own signal, the note's frequency
    // (`input` = voice.hz), so a Phase Accumulator preset (In → its group → hz + freq → phasor) plays the note as the
    // meta module did. MD.2: a nested group's main input means what its own In reaches inside it (groupReads).
    if (!w.fromNoteSource() && sourcePort != graph::kNone && w.port == kGroupInPort) {
      const LDev& sd = devs[lw.fromNode][lw.fromDev];
      // What this cable's target makes of a note's signal.
      auto targetReads = [&] {
        meta::Reads reads = meta::Reads::Signal;
        if (!dd.bypass && isAtomDevice(*dd.device) && lw.paramNode == graph::kNone) reads = meta::Reads::Frequency;
        // BR.AL: a KNOB (a real param) reads the note's Hz: keytracking, per voice (a Depth cable: as a pitch,
        // wire_depth.h).
        if (!dd.bypass && !lw.input && lw.paramNode != graph::kNone) reads = meta::Reads::Frequency;
        if (!dd.bypass && isGroupDevice(*dd.device) && lw.paramNode == graph::kNone)
          reads = w.param == kGroupOutPort ? outReads(dd.device->id, 0)  // BR20.A: its own Out: what that reaches
                                           : groupReads(dd.device->id, 0);  // MD.2: what its In reaches inside it means
        if (lw.input && !dd.bypass && isMetaDevice(*dd.device))
          if (const meta::Type* t = meta::findType(metaDeviceType(*dd.device)))
            if (const int32_t i = t->inputIndex(w.param); i >= 0) reads = t->inputs[static_cast<size_t>(i)].reads;
        return reads;
      };
      // BR20.A: marked, never silent (BR22.H: unless the group reached ignores its In anyway).
      auto refusal = [&] {
        return isGroupDevice(*dd.device) && lw.paramNode == graph::kNone && w.param != kGroupOutPort && deafIn(dd.device->id, 0)
                   ? st.reason
                   : WireRefusal::Notes;
      };
      if (const meta::Reads carried = sd.callee != &groupNotesPatch() && isGroupDevice(*sd.device) ? noteCarried(w.from, 0) : meta::Reads::Signal;
          carried != meta::Reads::Signal && targetReads() != carried) {
        st.status = WireStatus::Inactive;  // MD.5: the nested In carries the note's Hz (or phase) for another reader
        st.reason = refusal();
        wp.states.push_back(st);
        continue;
      }
      if (sd.callee == &groupNotesPatch()) {
        const meta::Reads reads = targetReads();
        if (reads == meta::Reads::Phase) {
          sourcePort = signalOutput(*sd.callee, "phase");
        } else if (reads != meta::Reads::Frequency) {
          st.status = WireStatus::Inactive;
          st.reason = refusal();
          wp.states.push_back(st);
          continue;
        }
      } else if (lw.input && !dd.bypass && isMetaDevice(*dd.device) && isGroupDevice(*sd.device) &&
                 unfedGroup(w.from, 0)) {
        st.status = WireStatus::Inactive;  // NZ.1: nothing reaches the group's In (above)
        wp.states.push_back(st);
        continue;
      }
    }
    // EQ.3 (lower.h "Structural value blocks"): a stepped or constant value block's wire into an atom block's `real const`
    // input (the svf's mode and stages) sets it to the block's knob value, a literal at the call (as a setting).
    if (pin == graph::kNone && sourcePort != graph::kNone && !lw.fromTrack && !w.fromNoteSource() && !dd.bypass &&
        lw.fromNode == lw.toNode && atomConstInput(*dd.device, w.param)) {
      const LDev& sd = devs[lw.fromNode][lw.fromDev];
      auto& feeds = wp.constFeeds[dd.device->id.value];
      if (!sd.bypass && steppedOrConstant(*sd.device) && w.port == kValueOutput &&
          std::none_of(feeds.begin(), feeds.end(), [&](const auto& f) { return f.first == w.param; })) {
        feeds.emplace_back(w.param, valueBlockValue(sd));
        wp.states.push_back(st);
        continue;
      }
    }
    if (sourcePort == graph::kNone || pin == graph::kNone) {
      st.status = WireStatus::Invalid;
      wp.states.push_back(st);
      continue;
    }
    lw.fromPort = static_cast<uint16_t>(sourcePort);
    lw.toPin = static_cast<uint16_t>(pin);
    // IG.1-2 (lower.h "Voice contexts"): a per-voice source stays per voice only into a device of the same voice context
    // that runs per note (or its group's Out), through a cable that is not single-signal; anything else reads it
    // through the cable's reducer (a cable leaving the group, a single-signal one). Into an instrument group's Out, a
    // term that is not per note (single-signal, a member that runs once, a signal from outside) is added once after
    // the voices' sum (LWire::outGlobal).
    const bool voiceSource = voiceSourceAt(lw.fromPort);
    const VoiceContext* sctx = lw.fromTrack || w.fromNoteSource() ? nullptr : ctxOf(w.from);
    const bool intoOut = isContextGroup(dd) && w.param == kGroupOutPort;
    const bool sameContext = lw.fromNode == lw.toNode && tctx != nullptr &&
                             (w.fromNoteSource() ? tctx->source == w.noteSource : sctx == tctx);
    const bool keepsVoices = sameContext && (dd.voice || intoOut) && !w.single;
    lw.reduce = voiceSource && !keepsVoices;
    lw.outGlobal = intoOut && !(voiceSource && keepsVoices);
    lw.broadcast = !voiceSource && dd.voice && !lw.fromTrack;
    if (lw.fromNode != lw.toNode) {
      if (twoInstruments(lw.fromNode, lw.toNode)) {  // a track cycle through two instrument tracks (IG.3)
        refuse(st);
        continue;
      }
      tadj[lw.fromNode].push_back(lw.toNode);
    }
    // TMM.10-fix2: a note source depends on nothing in the graph: no cycle can pass through it (no signal point).
    if (lw.notes != nullptr) {
      wp.states.push_back(st);
      wp.wires.push_back(lw);
      continue;
    }
    // A delay-free cycle: the target reaches the source.
    const uint32_t from = lw.fromTrack ? nodeBase[lw.fromNode] : devOut(lw.fromNode, lw.fromDev, lw.fromPort);
    const uint32_t to = devIn(lw.toNode, lw.toDev, point);
    lw.delayed = reach(adj, to, seen, from);
    if (lw.delayed) {
      reach(adj, to, seen);  // (voiceLoop reads all `to` reaches)
      // TMM.13-fix1 H3 / IG.1-2: across a voice sum (a single-signal path back into the voices: IG.3).
      if (voiceLoop(from, to) || (lw.reduce && voicePoint[to] == 1)) {
        refuse(st);
        continue;
      }
      st.status = WireStatus::Delayed;
    } else {
      adj[from].push_back(to);
    }
    wp.states.push_back(st);
    wp.wires.push_back(lw);
  }
  // RT.2 (lower.h "Audio In"): the Audio In cables. A start at a block or a track's own signal is an LWire (toRecord: its
  // source exported as m<wire>, every channel, voices summed); a start at a mixer's output is the track's `post` export
  // (Lowered here, wired by lower()); the master's (Resampling) is lower()'s too. A cable whose source or recording track
  // is not lowered (inactive, frozen away) is Inactive: the Audio In reads silence. Loops are refused by the document
  // (audio_in.h "Loops"); one the planner still sees is delayed like any cross-track wire.
  bool anyAudioIn = false;
  if (audioIns != nullptr)
    for (const Wire& w : *audioIns) {
      anyAudioIn = true;
      WireState st{w.id, WireStatus::Lowered};
      const auto t = nodeOfTrack.find(w.recordInput.value);
      const bool recording = t != nodeOfTrack.end() && pl.nodes[t->second].kind == Kind::Audio;
      LWire lw;
      lw.wire = &w;
      lw.reducer = WireReducer::Sum;
      if (w.fromMixerOut()) {
        if (!recording || nodeOfTrack.count(w.mixerOut.value) == 0) st.status = WireStatus::Inactive;
        wp.states.push_back(st);
        continue;
      }
      if (w.fromNoteSource()) {
        const auto a = nodeOfTrack.find(w.noteSource.value);
        if (!recording || a == nodeOfTrack.end() || pl.nodes[a->second].kind == Kind::Midi || !w.port.empty()) {
          st.status = a != nodeOfTrack.end() && recording ? WireStatus::Invalid : WireStatus::Inactive;
          wp.states.push_back(st);
          continue;
        }
        lw.fromTrack = true;
        lw.fromNode = a->second;
        lw.fromDev = graph::kNone;
      } else {
        const auto a = where.find(w.from.value);
        if (!recording || a == where.end()) {
          st.status = WireStatus::Inactive;
          wp.states.push_back(st);
          continue;
        }
        std::tie(lw.fromNode, lw.fromDev) = a->second;
        const LDev& sd = devs[lw.fromNode][lw.fromDev];
        const uint32_t sp = signalOutput(*sd.callee, w.port);
        if (sp == graph::kNone || (sd.bypass && sp != 0)) {
          st.status = WireStatus::Invalid;
          wp.states.push_back(st);
          continue;
        }
        lw.fromPort = static_cast<uint16_t>(sp);
        lw.reduce = voiceAt(sd, sp);
      }
      lw.toNode = t->second;
      lw.toDev = graph::kNone;
      lw.toRecord = lw.input = true;
      const uint32_t from = lw.fromTrack ? nodeBase[lw.fromNode] : devOut(lw.fromNode, lw.fromDev, lw.fromPort);
      const uint32_t to = nodeBase[lw.toNode];  // the recording track's source (its monitor mix)
      if (lw.fromNode != lw.toNode) tadj[lw.fromNode].push_back(lw.toNode);
      lw.delayed = reach(adj, to, seen, from);
      if (lw.delayed) st.status = WireStatus::Delayed;
      else adj[from].push_back(to);
      wp.states.push_back(st);
      wp.wires.push_back(lw);
    }
  if (anyChain || anyAudioIn || reps != nullptr) {  // back to id order (lower.h: sums into one input follow it, after the chain links)
    std::stable_sort(wp.states.begin(), wp.states.end(), [](const WireState& a, const WireState& b) { return a.id < b.id; });
    std::stable_sort(wp.wires.begin(), wp.wires.end(), [](const LWire& a, const LWire& b) { return a.wire->id < b.wire->id; });
  }
  // MX.5 (lower.h "Aligned cables"): the cables of a track's top level into one top-level block (a device, or a group
  // with everything inside it) arrive aligned: one set per (track, block) with at least two cables, one of them into a
  // signal input (the delayable ones; a cable into a param is modulation and never delayed, but its arrival counts).
  {
    auto topOf = [&](DeviceId d) -> DeviceId {
      for (uint32_t k = 0; k <= kMaxGroupDepth; ++k) {
        const auto at = where.find(d.value);
        if (at == where.end()) return d;
        const Device& dv = *devs[at->second.first][at->second.second].device;
        if (!dv.group.valid()) return d;
        d = dv.group;
      }
      return d;
    };
    std::map<std::pair<uint32_t, uint32_t>, std::vector<uint32_t>> sets;  // (node, top block) → wires (index)
    for (uint32_t i = 0; i < wp.wires.size(); ++i) {
      const LWire& w = wp.wires[i];
      if (w.toMixer || w.toNoteStage || w.toRecord || w.outGlobal || w.delayed || w.notes != nullptr || w.reduce ||
          w.broadcast || w.toDev == graph::kNone || ctxOf(w.wire->to) != nullptr)
        continue;
      if (!w.fromTrack && !w.wire->fromNoteSource() && w.fromNode == w.toNode && ctxOf(w.wire->from) != nullptr) continue;
      const DeviceId top = topOf(w.wire->to);
      // top level: no group holds both ends (a source on another track, the track's own signal, or outside `top`)
      if (w.fromNode == w.toNode && !w.fromTrack && !w.wire->fromNoteSource() && topOf(w.wire->from) == top) continue;
      sets[{w.toNode, top.value}].push_back(i);
    }
    for (const auto& [key, list] : sets) {
      // A block on the track's main path also takes the path's signal (the chain: no wire of the plan) — a cable too.
      const auto at = where.find(key.second);
      const LDev* top = at == where.end() || at->second.first != key.first ? nullptr : &devs[at->second.first][at->second.second];
      const bool chain = top != nullptr && top->top && !top->offPath && !top->remote && !top->plays && !top->notesIn && !top->bypass;
      if (list.size() + (chain ? 1u : 0u) < 2) continue;
      if (!chain && std::none_of(list.begin(), list.end(), [&](uint32_t i) { return wp.wires[i].signalIn; })) continue;
      for (const uint32_t i : list) wp.align.emplace(wp.wires[i].wire->id.value, key.second);
      if (chain) wp.alignChain.insert(key.second);
    }
  }
  wp.into.resize(pl.nodes.size());
  wp.outOf.resize(pl.nodes.size());
  for (uint32_t i = 0; i < wp.wires.size(); ++i) {
    const LWire& w = wp.wires[i];
    if (w.toNode < wp.into.size() && !w.toRecord) wp.into[w.toNode].push_back(i);  // (RT.2: read from Plan::audioIn)
    if (w.fromNode < wp.outOf.size()) wp.outOf[w.fromNode].push_back(i);
  }
  return wp;
}
// A device's call node: named d<id>, NodeId nodeIdFor(Device, id, 0); the settings the user set become literals at
// their `real const` inputs; params stay unconnected (runtime params d<id>__<name>, linked by the app).
// EQ.3: a const input a value block's wire sets (WirePlan::constFeeds) takes that value instead of a setting.
graph::NodeIndex callDevice(Ir& ir, const LDev& d, const WirePlan* wp) {
  const graph::NodeIndex c = ir.call(wp != nullptr ? wp->signature(*d.callee) : graph::subcircuitSignature(*d.callee),
                                     nodeIdFor(NodeRole::Device, d.device->id.value, 0));
  graph::Patch& p = ir.patch();
  p.setNodeName(c, "d" + std::to_string(d.device->id.value));
  const std::vector<std::pair<std::string, double>>* feeds = nullptr;
  if (wp != nullptr && !d.bypass)
    if (const auto it = wp->constFeeds.find(d.device->id.value); it != wp->constFeeds.end()) feeds = &it->second;
  auto fed = [&](std::string_view name) {
    return feeds != nullptr && std::any_of(feeds->begin(), feeds->end(), [&](const auto& f) { return f.first == name; });
  };
  for (const DeviceValue& v : d.device->settings) {
    const auto in = p.findInput(c, v.name);
    if (!in || p.inputType(c, *in).rate != graph::Rate::Const) continue;  // not a setting of this patch (any more)
    if (fed(v.name)) continue;
    p.connect(ir.literal(v.value), PortRef{c, static_cast<uint16_t>(*in)});
  }
  if (feeds != nullptr)
    for (const auto& [name, value] : *feeds)
      if (const auto in = p.findInput(c, name); in && p.inputType(c, *in).rate == graph::Rate::Const)
        p.connect(ir.literal(value), PortRef{c, static_cast<uint16_t>(*in)});
  return c;
}

// ---- Building a track patch's devices (T4.1) ------------------------------------------

// TMM.10: a meta voice run's release after note-off (lower.h "Meta modules"): long enough not to click, short enough
// to read as the note's end (an Envelope meta module in the run shapes the real release, TMM.11).
constexpr double kMetaReleaseSeconds = 0.005;

constexpr PortRef kPending{graph::kNone, 0};


// What building one track patch keeps.
// IG.1-2: an instrument group's end as playGroup decided it (finishGroups wires it once the members are called).
struct GroupEnd {
  uint32_t group = 0;                                // device index of the group
  std::vector<std::pair<uint32_t, uint16_t>> dones;  // (member device index, its `done` output)
  PortRef ramp{graph::kNone, 0};                     // the release ramp's `done` (none: no ramp)
  // BR.C: the enders behind Out that are not last (a block after them): the release ramp starts once they are all done
  // (`held`: the ramp's pending input, the AND of their `done`s; `notGate` when none of them is called).
  std::vector<std::pair<uint32_t, uint16_t>> behind;
  PortRef held{graph::kNone, 0}, notGate{graph::kNone, 0};
};

struct Build {
  Ir& ir;
  const LowerOptions& o;
  const TrackDevs& td;
  std::vector<NodeIndex> calls;  // per lowered device: its call node
  // TMM.10-fix2: the pitch the devices hear (the last tuning node's hz; kPending without tuning nodes: voice.hz is it).
  PortRef tunedHz = kPending;
  // TX.patching: what a free device's audio input reads while no wire reaches it (a wire replaces it).
  PortRef freeZero = kPending;
  // TX.all-free: the track's own signal (its input, clips or sends: what its main path starts from; kPending on a MIDI
  // track), read by wires from the source's main port that are not links of the path.
  PortRef sourceX = kPending;
  PortRef c0() { return ir.konst(0.0, kC0); }
  PortRef c1() { return ir.konst(1.0, kC1); }
  PortRef time() { return ir.konst(static_cast<double>(o.smoothingMs) * 1e-3, kCTime); }
  const Track* track = nullptr;  // the track whose patch this is; null: none
  std::vector<LoweredProject::MetaResource>* resources = nullptr;  // TX.spectrum: the analysis taps' slots
  // With several voice contexts (TrackDevs::contexts) the track's `done` is the AND of theirs, made at the end (each
  // `done` and the device it ends); `allDone` false: one has none (the engine's own end).
  bool multi = false;
  std::vector<std::pair<PortRef, uint32_t>> dones;
  bool allDone = true;
  const Callees* lib = nullptr;
  const WirePlan* wp = nullptr;
  const Plan* pl = nullptr;  // GU.1: its automated params (Plan::laned); null: none
  uint32_t node = 0;  // this patch's plan node
  // IG.1-2 (lower.h "Voice contexts"): per lowered device, a voice context's output (an instrument group's voices
  // summed), what its `y` / main output gives everything outside; and the pending input the
  // single-signal terms into an instrument group's Out are added at (kPending: none).
  std::vector<PortRef> ctxOut, outGlobalPin;
  std::vector<GroupEnd> ends;
  // SI.4: an instrument group's release ramp (its per-voice `env`, by the group's device id; none when enders end the
  // voices): a voice's signal summed into a member that runs once is faded by it first, as its Out terms are.
  std::unordered_map<uint32_t, PortRef> rampEnv;
  // WI.2 (lower.h "Cut wires"): where each wire and main-path link meets this patch (null: not wanted), this patch's
  // graph track index, and its track's main path (the link into each block on it).
  std::vector<WireEnd>* wireEnds = nullptr;
  // MX.5 (lower.h "Aligned cables"): this patch's aligned sets, and the set of each top-level block (its device id).
  std::vector<graph::AlignSet> align;
  std::unordered_map<uint32_t, uint32_t> alignAt;
  uint32_t graphTrack = 0;
  const MainPath* path = nullptr;
  // FD.2 (lower.h "Lane cables"): whether wire `w` is a lane cable (estimated wider than stereo: pq/document/lanes.h).
  bool laneCable(WireId w) const noexcept;
  uint16_t fanOf(WireId w) const noexcept;  // BR.Z2
  // BR25.A (lower.h "Lane cables" MERGE): the channels of lane cable `w` where it is merged to stereo (0: not).
  uint16_t mergeOf(WireId w) const noexcept;
  uint16_t mergeOf(const LWire& w) const noexcept;
  bool lanesStay(const LWire& w) const noexcept;  // it brings lanes and is not merged
  // FD.5 (lower.h "Lane mask"): per lowered device, its main output behind its lane mask (kPending: no mask — its
  // call's own output), and the masks' pass-through picks, wired to what reaches the module's main input once every
  // wire is in (finishMasks).
  struct MaskPass {
    NodeIndex call = graph::kNone;
    uint16_t pin = 0;              // the module's main input
    std::vector<NodeIndex> picks;  // the `channel` atoms of the lanes that pass (their x unconnected until then)
  };
  std::vector<PortRef> maskOut;
  std::vector<MaskPass> maskPass;
  // BR21.B (lower.h "Group Mix"): each group crossfade, its dry and Mix inputs connected once every device is called and
  // every wire is in (finishMixes): the dry is what reaches the group's main input (so a replicated group's lanes, an
  // off-path group's cables are the dry as they are its input).
  struct MixPass {
    NodeIndex call = graph::kNone;
    uint16_t pin = 0;            // the group's main input
    NodeIndex dry = graph::kNone, out = graph::kNone;  // the dry's `latency`, the muladd
    PortRef frames, wet;
    uint32_t mix = 0;            // the Mix block's lowered index
    uint16_t lanes = 0;          // BR25.A: the dry is a lane cable of so many channels, the wet is not: merged
    uint16_t fan = 0;            // BR25.A2: the wet is one, the dry is stereo: given to the lanes
  };
  std::vector<MixPass> mixPass;
  // The Mix blocks of this patch's groups (mixDevice asks for each group: found in one pass over its devices and cables).
  struct MixBlocks {
    bool made = false;
    std::unordered_map<uint32_t, uint32_t> of;     // the id of the group it is in → its lowered index (the first)
    std::unordered_map<uint32_t, uint32_t> inner;  // SL.3: … of the replicated group whose inner instance it is in
    std::vector<uint8_t> driven;                   // per lowered device: a Mix block a cable goes into (empty: no Mix block)
  };
  MixBlocks mixBlocks;
  std::vector<PortRef> laneIndex;  // BR25.A2: the constants 0, 1, 2 … (lanesTwice)
  std::vector<uint32_t> lanesShown;  // BR25.A3: the analysers (lowered indices) finishMixAnalysers gave the merged lanes
  void wireEnd(WireId w, PortRef from, NodeIndex to, uint32_t entity) {
    if (wireEnds != nullptr && w.valid() && from.node != graph::kNone && to != graph::kNone)
      wireEnds->push_back(WireEnd{w, graphTrack, ir.idOf(from.node).value, ir.idOf(to).value, entity});
  }
};

bool Build::laneCable(WireId w) const noexcept {
  return lib != nullptr && lib->cables != nullptr && !lib->cables->lanes.empty() && lib->cables->lanes.of(w) != 0;
}
// BR.Z2 (lower.h "Lane cables" FAN; lanes.h LaneWidths::fanned): the channels stereo cable `w` is fanned out to (0: not).
uint16_t Build::fanOf(WireId w) const noexcept {
  return lib != nullptr && lib->cables != nullptr && !lib->cables->lanes.fanned.empty() ? lib->cables->lanes.fanOf(w) : uint16_t{0};
}
// `x` (a stereo signal; a mono one gives both) on `channels` channels as the Lanes module lays it out: L R L R … —
// pack(channel(x, 0), channel(x, 1), …). `channel` and `pack` are aliases (no op is scheduled: the lanes read the
// source's two buffers). BR22.E: an odd count (mono lanes) has a middle lane (lanes.h laneEar), (L + R) / 2: one op.
// Node ids: the four given (left, right, the middle, the pack).
PortRef fanOut(Build& b, PortRef x, uint16_t channels, uint32_t idL, uint32_t idR, uint32_t idMid, uint32_t idPack) {
  const PortRef l = b.ir.atom("channel", {x, b.c0()}, idL);
  const PortRef r = b.ir.atom("channel", {x, b.c1()}, idR);
  const PortRef mid = channels % 2 != 0 ? b.ir.atom("lerp", {l, r, b.ir.konst(0.5, kCHalf)}, idMid) : l;
  if (channels == 1) return mid;
  std::vector<PortRef> ins;
  ins.reserve(channels);
  for (uint32_t c = 0; c < channels; ++c) {
    const LaneEar ear = laneEar(channels, c);
    ins.push_back(ear == LaneEar::Left ? l : ear == LaneEar::Right ? r : mid);
  }
  return b.ir.atom("pack", std::span<const PortRef>(ins), idPack, static_cast<uint16_t>(ins.size()));
}
// BR25.A2 (lanes.h LaneWidths::fanned): the same with ids from the pool of stateless nodes; and `x`, the N mono lanes of cable
// `w`, as N stereo lanes: lane k on 2k and 2k + 1 (aliases).
PortRef fanOut(Build& b, PortRef x, uint16_t channels) {
  const uint32_t l = b.ir.pooledId(), r = b.ir.pooledId(), mid = b.ir.pooledId(), all = b.ir.pooledId();
  return fanOut(b, x, channels, l, r, mid, all);
}
PortRef lanesTwice(Build& b, PortRef x, WireId w) {
  std::vector<PortRef> both;
  const uint32_t n = b.lib->cables->lanes.of(w);
  both.reserve(2 * n);
  for (uint32_t k = 0; k < n; ++k) {
    if (b.laneIndex.size() == k) b.laneIndex.push_back(k == 0 ? b.c0() : k == 1 ? b.c1() : b.ir.literal(static_cast<double>(k)));
    const PortRef lane = b.ir.atom("channel", {x, b.laneIndex[k]}, b.ir.pooledId());
    both.push_back(lane);
    both.push_back(lane);
  }
  return b.ir.atom("pack", std::span<const PortRef>(both), b.ir.pooledId(), static_cast<uint16_t>(both.size()));
}
uint16_t Build::mergeOf(WireId w) const noexcept {
  return lib != nullptr && lib->cables != nullptr && !lib->cables->lanes.merged.empty() ? lib->cables->lanes.mergeOf(w) : uint16_t{0};
}
uint16_t Build::mergeOf(const LWire& w) const noexcept {
  const uint16_t n = mergeOf(w.wire->id);
  return n != 0 && w.picked.valid() ? lib->cables->lanes.of(w.picked) : n;
}
bool Build::lanesStay(const LWire& w) const noexcept {
  return laneCable(w.picked.valid() ? w.picked : w.wire->id) && mergeOf(w) == 0;
}
// BR25.A (lower.h "Lane cables" MERGE; lanes.h LaneWidths::merged): `x`, `lanes` channels wide, merged to left / right as a
// Merge module does it (devices.h laneMergePatch). Node: `id`.
PortRef mergeLanes(Build& b, PortRef x, uint16_t lanes, uint32_t id) {
  const NodeIndex c = b.ir.call(graph::subcircuitSignature(laneMergePatch(lanes)), id);
  b.ir.patch().connect(x, PortRef{c, 0});
  return PortRef{c, 0};
}
// The same for what lane cable `w` brings (node: the wire's kWNote slot: a note source brings no lanes). A width error
// here names `w`, the cable the link then cuts.
PortRef mergeCable(Build& b, PortRef x, WireId w, uint16_t lanes) {
  const PortRef y = mergeLanes(b, x, lanes, nodeIdFor(NodeRole::Wire, w.value, 8 /* kWNote */));
  b.wireEnd(w, x, y.node, w.value);
  return y;
}

constexpr graph::PortType kVoiceDone = graph::portType(graph::Kind::Bool, graph::Rate::Infer, graph::Poly::Voice, 1);
// A voice context's `done` (kPending: it has none): the track's own output when it is the only one, else one term of
// the AND made at the end (finishDones).
void voiceDone(Build& b, PortRef done, uint32_t device) {
  if (!b.multi) {
    if (done.node != graph::kNone) b.ir.output("done", kVoiceDone, done, kDone);
    return;
  }
  if (done.node == graph::kNone) b.allDone = false;
  else b.dones.emplace_back(done, device);
}
// Device node slots of a voice context's block (NodeRole::Device, k 6 / 7: free slots): its voices summed for a remote
// placeholder, its `done` in the AND of the track's.
enum DevK : uint32_t { kDVoiceSum = 6, kDDone = 7, kDRanged = 8, kDAlign = 9, kDMixDry = 10, kDMixSub = 11, kDMixOut = 12 };  // (BR21.B kDMix*: mixDevice; BR25.A3 an analyser's: lanesMerged)  // (MX.5 kDAlign: alignedChainInput)  // (kDRanged, FD.3: a ranged value block's root param)
void finishDones(Build& b) {
  if (!b.multi || !b.allDone || b.dones.empty()) return;
  PortRef d = b.dones.front().first;
  for (size_t i = 1; i < b.dones.size(); ++i)
    d = b.ir.atom("and", {d, b.dones[i].first}, nodeIdFor(NodeRole::Device, b.dones[i].second, kDDone));
  b.ir.output("done", kVoiceDone, d, kDone);
}
// The main output of device `k` (just called) behind its lane mask: pack(lane 0, …, lane N − 1), a processed lane the
// call's output channel, any other lane the channel of what reaches the module's main input (connected in finishMasks).
// All structural aliases: no op. No mask: nothing is made. SL.1: the pack is over the cable's CHANNELS, each by its
// lane's bit (LaneShape::laneOf: a stereo lane's two channels pass or are processed together).
void maskDevice(Build& b, uint32_t k) {
  const LDev& d = b.td[k];
  const LaneMask m = laneMaskOf(b.lib, d);
  if (m.lanes == 0 || b.calls[k] == graph::kNone) return;
  if (b.maskOut.empty()) b.maskOut.assign(b.td.size(), kPending);
  graph::Patch& p = b.ir.patch();
  Build::MaskPass pass;
  pass.call = b.calls[k];
  pass.pin = static_cast<uint16_t>(audioInIndex(*d.callee));
  const uint32_t channels = m.shape.channels();
  const NodeIndex pack = b.ir.pooled("pack", static_cast<uint16_t>(channels));
  for (uint32_t i = 0; i < channels; ++i) {
    const NodeIndex ch = b.ir.pooled("channel", 0);
    p.connect(b.ir.literal(static_cast<double>(i)), PortRef{ch, 1});
    if ((m.off >> m.shape.laneOf(i) & 1u) != 0) pass.picks.push_back(ch);
    else p.connect(PortRef{b.calls[k], 0}, PortRef{ch, 0});
    p.connect(PortRef{ch, 0}, PortRef{pack, static_cast<uint16_t>(i)});
  }
  b.maskOut[k] = PortRef{pack, 0};
  b.maskPass.push_back(std::move(pass));
}
// FD.11 / FD.12 (lower.h "Lane tabs"): `all` — a value block's knob position (param rate, 0 … 1) — as N lanes:
//     clip(all + lerp(lo, hi, pack(t 0, …, t N − 1)) + pack(offset 0, …, offset N − 1), 0, 1)
// the spread's term only with a spread (lo / hi its root params d<id>__value__sp_lo / _hi, declared −1 … 1; t i the
// Spread module's fractions, root params d<id>__value__sp_t<i> declared 0 … 1, SW-B-09), the offsets' only with an
// offset (a lane with one its own root param d<id>__value__l<i>, declared −1 … 1, any other 0). All broadcasts over the
// packs; the lerp, the adds and the clip run once per block on N lanes. Nodes from the literal pool (stateless), but
// the t i and their pack (the device id's own slots). SL.1: the packs are over the cable's CHANNELS — lane i's t i and
// offset on each of its channels (lanes.h laneChannels); the params stay one per LANE.
PortRef laneOffsets(Build& b, PortRef all, const LaneTabs& t, DeviceId device) {
  graph::Patch& p = b.ir.patch();
  graph::ParamDecl decl;
  decl.defaultValue = graph::Constant::real(0.0);
  decl.hasRange = true;
  decl.rangeMin = graph::Constant::real(-1.0);
  decl.rangeMax = graph::Constant::real(1.0);
  const std::string prefix = "d" + std::to_string(device.value) + "__";
  PortRef sum = all;
  if (t.spread.on) {  // FD.12: the spread — lo + (hi − lo) · t i
    // SW-B-09: the t i are root params d<id>__value__sp_t<i> (declared 0 … 1; addParams writes spreadFraction), so a
    // shape or seed change is a param write. Their node ids: the device id's TuningNode slots (lane) and its SendInput
    // slot 0 (the pack): a device id is never a tuning's or a track's (one IdSource), so the literal pool is not spent.
    graph::ParamDecl fd;
    fd.defaultValue = graph::Constant::real(0.0);
    fd.hasRange = true;
    fd.rangeMin = graph::Constant::real(0.0);
    fd.rangeMax = graph::Constant::real(1.0);
    const PortRef frac = b.ir.atom("pack", {}, nodeIdFor(NodeRole::SendInput, device.value, 0), t.shape.channels());
    for (uint32_t lane = 0; lane < t.lanes; ++lane) {
      const PortRef ti = b.ir.paramDecl(prefix + laneSpreadFractionName(kValueParam, lane), fd, nodeIdFor(NodeRole::TuningNode, device.value, lane));
      for (const uint16_t ch : laneChannels(t.shape, lane)) p.connect(ti, PortRef{frac.node, ch});
    }
    const PortRef lo = b.ir.pooledParam(prefix + laneSpreadParamName(kValueParam, LaneSpreadPart::Lo), decl);
    const PortRef hi = b.ir.pooledParam(prefix + laneSpreadParamName(kValueParam, LaneSpreadPart::Hi), decl);
    const NodeIndex lerp = b.ir.pooled("lerp", 0);
    p.connect(lo, PortRef{lerp, 0});
    p.connect(hi, PortRef{lerp, 1});
    p.connect(frac, PortRef{lerp, 2});
    const NodeIndex add = b.ir.pooled("add", 0);
    p.connect(sum, PortRef{add, 0});
    p.connect(PortRef{lerp, 0}, PortRef{add, 1});
    sum = PortRef{add, 0};
  }
  if (!t.over.empty()) {
    const NodeIndex pack = b.ir.pooled("pack", t.shape.channels());
    size_t j = 0;
    for (uint32_t lane = 0; lane < t.lanes; ++lane) {
      PortRef src = b.c0();
      if (j < t.over.size() && t.over[j].first == lane) {
        src = b.ir.pooledParam(prefix + laneParamName(kValueParam, lane), decl);
        ++j;
      }
      for (const uint16_t ch : laneChannels(t.shape, lane)) p.connect(src, PortRef{pack, ch});
    }
    const NodeIndex add = b.ir.pooled("add", 0);
    p.connect(sum, PortRef{add, 0});
    p.connect(PortRef{pack, 0}, PortRef{add, 1});
    sum = PortRef{add, 0};
  }
  const NodeIndex clip = b.ir.pooled("clip", 0);
  p.connect(sum, PortRef{clip, 0});
  p.connect(b.c0(), PortRef{clip, 1});
  p.connect(b.c1(), PortRef{clip, 2});
  return PortRef{clip, 0};
}

// Every wire is in: the lanes that pass read what drives each masked module's main input (nothing: silence).
PortRef outOf(Build& b, uint32_t k, uint16_t port);
const Build::MixBlocks& mixBlocksOf(Build& b, const LaneReplicas* reps) {
  Build::MixBlocks& m = b.mixBlocks;
  if (m.made) return m;
  m.made = true;
  detail::countScan(Scan::GroupMixes);
  std::unordered_map<uint32_t, uint32_t> at;  // device id → its first lowered index (made for a block in an inner instance)
  for (uint32_t i = 0; i < b.td.size(); ++i) {
    const Device& d = *b.td[i].device;
    if (!d.active || b.td[i].callee == nullptr || !isGroupMixBlock(d)) continue;
    if (m.driven.empty()) m.driven.assign(b.td.size(), 0);
    m.of.emplace(d.group.value, i);
    if (reps == nullptr || !reps->synthetic(d.group.value)) continue;
    if (at.empty())
      for (uint32_t x = 0; x < b.td.size(); ++x) at.emplace(b.td[x].device->id.value, x);
    if (const auto x = at.find(d.group.value); x != at.end()) m.inner.emplace(b.td[x->second].device->group.value, i);
  }
  if (!m.driven.empty() && b.wp != nullptr)
    for (const uint32_t j : b.wp->wiresInto(b.node)) {
      const LWire& w = b.wp->wires[j];
      if (!w.input && w.wire != nullptr && w.toDev < b.td.size() && w.wire->to == b.td[w.toDev].device->id) m.driven[w.toDev] = 1;
    }
  return m;
}
// BR21.B (lower.h "Group Mix"; model.h kGroupMixSetting): group `k` (just called, behind its mask) with a Mix block that
// is below 100 % or driven: its main output becomes dry + Mix · (wet − dry), wet its output, dry its In (the callee's
// `input`) through a `latency` the compiler sets to the wet's arrival (an aligned set: graph::AlignSet), so a module with
// latency (a lookahead, an oversampled region's converters) mixes in time. At 100 % undriven: nothing (no node).
void mixDevice(Build& b, uint32_t k) {
  const LDev& d = b.td[k];
  if (d.callee == nullptr || d.remote || b.calls[k] == graph::kNone || !isGroupPatch(*d.callee) || d.callee == &groupNotesPatch())
    return;
  // SL.3 (lower.h "Replicated groups"): a replicated group G keeps its place and cables, its members move into one inner
  // helper group per lane (instance 0 the document's, holding the Mix block; the Mix — a control — is not copied). The
  // crossfade is G's, over all its lanes (In and Out are the whole lane cable); the inner instances have none.
  const LaneReplicas* reps = b.lib != nullptr && b.lib->cables != nullptr && b.lib->cables->replicas.any() ? &b.lib->cables->replicas : nullptr;
  if (reps != nullptr && reps->helper(d.device->id.value)) return;  // an inner instance
  // (a lane copy of a group nested in a replicated one reads the document group's Mix block: controls are not copied)
  const uint32_t gid = reps != nullptr ? reps->original(d.device->id.value) : d.device->id.value;
  const Build::MixBlocks& blocks = mixBlocksOf(b, reps);
  uint32_t mix = graph::kNone;  // (the first of the list, directly in G or in an inner instance of it)
  if (const auto it = blocks.of.find(gid); it != blocks.of.end()) mix = it->second;
  if (const auto it = blocks.inner.find(d.device->id.value); it != blocks.inner.end() && (mix == graph::kNone || it->second < mix))
    mix = it->second;
  if (mix == graph::kNone) return;
  const DeviceId mixId = b.td[mix].device->id;
  const bool driven = blocks.driven[mix] != 0 || (b.pl != nullptr && b.pl->laneOf(mixId, kValueParam) != 0);
  if (!driven && groupMixFull(*b.td[mix].device)) return;
  const uint32_t pin = audioInIndex(*d.callee);
  if (pin == graph::kNone) return;
  const uint32_t id = d.device->id.value;
  Build::MixPass m;
  m.call = b.calls[k];
  m.pin = static_cast<uint16_t>(pin);
  m.wet = outOf(b, k, 0);
  m.frames = b.ir.konst(0.0, b.ir.pooledId());
  m.mix = mix;
  if (b.lib != nullptr && b.lib->cables != nullptr) {
    m.lanes = b.lib->cables->lanes.narrowOf(d.device->id);
    m.fan = b.lib->cables->lanes.widenOf(d.device->id);
  }
  const PortRef dry = b.ir.atom("latency", {kPending, m.frames}, nodeIdFor(NodeRole::Device, id, kDMixDry));
  const PortRef diff = b.ir.atom("sub", {m.wet, dry}, nodeIdFor(NodeRole::Device, id, kDMixSub));
  const PortRef out = b.ir.atom("muladd", {diff, kPending, dry}, nodeIdFor(NodeRole::Device, id, kDMixOut));
  m.dry = dry.node;
  m.out = out.node;
  if (b.maskOut.empty()) b.maskOut.assign(b.td.size(), kPending);
  b.maskOut[k] = out;
  b.mixPass.push_back(m);
}
// The crossfades' dry (what reaches the group's main input, else silence) and Mix, and the aligned set of each: the dry
// delayed to the wet's arrival.
void finishMixes(Build& b) {
  if (b.mixPass.empty()) return;
  graph::Patch& p = b.ir.patch();
  std::vector<PortRef> src(b.mixPass.size(), kPending);
  for (graph::WireIndex x = 0; x < p.wireCount(); ++x) {
    const graph::Wire& w = p.wire(x);
    for (size_t i = 0; i < b.mixPass.size(); ++i)
      if (w.to.node == b.mixPass[i].call && w.to.port == b.mixPass[i].pin) src[i] = w.from;
  }
  for (size_t i = 0; i < b.mixPass.size(); ++i) {
    const Build::MixPass& m = b.mixPass[i];
    PortRef in = src[i].node == graph::kNone ? b.c0() : m.lanes != 0 ? mergeLanes(b, src[i], m.lanes, b.ir.pooledId()) : src[i];
    if (src[i].node != graph::kNone && m.fan != 0) in = fanOut(b, in, m.fan);
    p.connect(in, PortRef{m.dry, 0});
    p.connect(outOf(b, m.mix, 0), PortRef{m.out, 1});
    graph::AlignSet set;
    set.cables.push_back(graph::AlignCable{b.ir.idOf(in.node), in.port, b.ir.idOf(m.frames.node)});
    set.cables.push_back(graph::AlignCable{b.ir.idOf(m.wet.node), m.wet.port, graph::NodeId{}});
    b.align.push_back(std::move(set));
  }
}

// BR25.A3: `x`, the signals of `lanes` stereo lanes added up, at the level a Merge of them has: what a mixer behind them plays.
// Node ids: slots of `analyser`, for which it is (it is no group: the group Mix's are free), so it is in the analyser's
// oversample region (assignOversampleRegions).
PortRef lanesMerged(Build& b, PortRef x, uint32_t lanes, DeviceId analyser) {
  const PortRef gain = b.ir.konst(laneMergeGain(lanes, true), nodeIdFor(NodeRole::Device, analyser.value, kDMixDry));
  return b.ir.atom("mul", {x, gain}, nodeIdFor(NodeRole::Device, analyser.value, kDMixOut));
}

// BR22.F (lower.h "Group Mix"; ticket 2026-12-21_21-41-29): the ANALYSERS at a crossfaded group's end — a member that
// passes its input on (meta::Type::analyser) and reads exactly what the group's Out receives, behind another such or
// beside them — read the group's OUTPUT, after its Mix: they show what the module puts out (Mix 0 %: the dry signal).
// What read one's output reads what drove it (the same signal), so nothing closes a loop. In a replicated group the
// one analyser reads the lanes merged, here the crossfade's pairs.
void finishMixAnalysers(Build& b) {
  if (b.mixPass.empty()) return;
  graph::Patch& p = b.ir.patch();
  const LaneReplicas* reps = b.lib != nullptr && b.lib->cables != nullptr && b.lib->cables->replicas.any() ? &b.lib->cables->replicas : nullptr;
  std::vector<std::pair<uint32_t, uint16_t>> analysers;  // (lowered index, its chain input's pin)
  for (uint32_t k = 0; k < b.td.size(); ++k) {
    const LDev& d = b.td[k];
    if (d.callee == nullptr || d.remote || b.calls[k] == graph::kNone || !isMetaDevice(*d.device)) continue;
    const meta::Type* t = meta::findType(metaDeviceType(*d.device));
    if (t == nullptr || !t->analyser) continue;
    if (const uint32_t pin = audioInIndex(*d.callee); pin != graph::kNone) analysers.emplace_back(k, static_cast<uint16_t>(pin));
  }
  if (analysers.empty()) return;
  auto wireInto = [&](PortRef to) {
    for (graph::WireIndex x = 0; x < p.wireCount(); ++x)
      if (p.wire(x).to == to) return x;
    return graph::WireIndex{graph::kNone};
  };
  auto sourceOf = [&](PortRef to) {
    const graph::WireIndex x = wireInto(to);
    return x != graph::kNone ? p.wire(x).from : kPending;
  };
  // What drives `from`, behind the analysers it passed.
  auto behind = [&](PortRef from) {
    for (size_t hops = 0; hops <= analysers.size(); ++hops) {
      const auto a = std::find_if(analysers.begin(), analysers.end(),
                                  [&](const auto& e) { return b.calls[e.first] == from.node && from.port == 0; });
      if (a == analysers.end()) return from;
      const PortRef s = sourceOf(PortRef{from.node, a->second});
      if (s.node == graph::kNone) return from;
      from = s;
    }
    return from;
  };
  auto less = [](const PortRef& x, const PortRef& y) { return std::tie(x.node, x.port) < std::tie(y.node, y.port); };
  for (const Build::MixPass& m : b.mixPass) {
    uint32_t g = graph::kNone;
    for (uint32_t k = 0; k < b.td.size(); ++k)
      if (b.calls[k] == m.call) g = k;
    if (g == graph::kNone) continue;
    const DeviceId gid = b.td[g].device->id;
    // What leaves the group: the signal at its Out; replicated: at each lane's inner group's.
    std::vector<PortRef> ends;
    auto addEnd = [&](uint32_t k) {
      const uint32_t pin = signalInput(*b.td[k].callee, kGroupOutPort);
      if (pin == graph::kNone) return;
      if (const PortRef s = sourceOf(PortRef{b.calls[k], static_cast<uint16_t>(pin)}); s.node != graph::kNone) ends.push_back(behind(s));
    };
    std::vector<uint32_t> inner;
    if (reps != nullptr)
      for (uint32_t k = 0; k < b.td.size(); ++k)
        if (b.td[k].device->group == gid && reps->helper(b.td[k].device->id.value) && b.td[k].callee != nullptr &&
            b.calls[k] != graph::kNone && isGroupPatch(*b.td[k].callee))
          inner.push_back(k);
    if (inner.empty()) addEnd(g);
    else for (const uint32_t k : inner) addEnd(k);
    if (ends.empty() || (!inner.empty() && ends.size() != inner.size())) continue;
    std::sort(ends.begin(), ends.end(), less);
    // (BR25.A3: with lanes on the Mix alone every lane ends at what is played once)
    ends.erase(std::unique(ends.begin(), ends.end()), ends.end());
    std::vector<std::pair<uint32_t, uint16_t>> tail;
    for (const auto& [k, pin] : analysers) {
      const DeviceId in = b.td[k].device->group;
      if (in != gid && std::none_of(inner.begin(), inner.end(), [&](uint32_t i) { return b.td[i].device->id == in; })) continue;
      const PortRef s = sourceOf(PortRef{b.calls[k], pin});
      if (s.node == graph::kNone) continue;
      std::vector<PortRef> reads{behind(s)};
      for (size_t i = 0; i < reads.size() && reads.size() < ends.size();) {  // (the lanes' cables into one input: adds)
        const NodeIndex n = reads[i].node;
        if (p.node(n).kind != graph::NodeKind::Atom || p.node(n).atom != graph::atomId("add")) {
          ++i;
          continue;
        }
        const PortRef x = sourceOf(PortRef{n, 0}), y = sourceOf(PortRef{n, 1});
        if (x.node == graph::kNone || y.node == graph::kNone) break;
        reads[i] = behind(x);
        reads.push_back(behind(y));
      }
      std::sort(reads.begin(), reads.end(), less);
      if (reads == ends) tail.emplace_back(k, pin);
    }
    if (tail.empty()) continue;
    // Around them first (each still knows what drives it), then their inputs.
    for (const auto& [k, pin] : tail) {
      PortRef src = sourceOf(PortRef{b.calls[k], pin});
      std::vector<PortRef> readers;
      for (const graph::Wire& w : p.wires())
        if (w.from == PortRef{b.calls[k], 0}) readers.push_back(w.to);
      if (const uint32_t n = reps != nullptr ? reps->analysedLanes(b.td[k].device->id.value) : 0u; n != 0 && !readers.empty())
        src = lanesMerged(b, src, n, b.td[k].device->id);
      b.lanesShown.push_back(k);
      for (const PortRef& to : readers) {
        p.disconnect(wireInto(to));
        p.connect(src, to);
      }
    }
    PortRef shown{m.out, 0};
    if (!inner.empty()) {
      PortRef sum[2] = {kPending, kPending};
      for (uint32_t c = 0; c < 2 * inner.size(); ++c) {
        const PortRef x = b.ir.atom("channel", {PortRef{m.out, 0}, b.ir.konst(static_cast<double>(c), b.ir.pooledId())}, b.ir.pooledId());
        PortRef& s = sum[c % 2];
        s = s.node == graph::kNone ? x : b.ir.atom("add", {s, x}, b.ir.pooledId());
      }
      const PortRef gain = b.ir.konst(laneMergeGain(static_cast<uint32_t>(inner.size()), true), b.ir.pooledId());
      shown = b.ir.atom("mul", {b.ir.atom("pack", {sum[0], sum[1]}, b.ir.pooledId(), 2), gain}, b.ir.pooledId());
    }
    for (const auto& [k, pin] : tail) {
      const PortRef in{b.calls[k], pin};
      p.disconnect(wireInto(in));
      p.connect(shown, in);
    }
  }
}

// BR25.A3: the other analysers of the replicated groups that hear lanes (lane_replicate.h "analysers"): those merged.
void finishLaneAnalysers(Build& b) {
  if (b.lib == nullptr || b.lib->cables == nullptr || b.lib->cables->replicas.analysers.empty()) return;
  graph::Patch& p = b.ir.patch();
  for (uint32_t k = 0; k < b.td.size(); ++k) {
    const LDev& d = b.td[k];
    const uint32_t n = b.lib->cables->replicas.analysedLanes(d.device->id.value);
    if (n == 0 || d.callee == nullptr || d.remote || b.calls[k] == graph::kNone) continue;
    if (std::find(b.lanesShown.begin(), b.lanesShown.end(), k) != b.lanesShown.end()) continue;
    const uint32_t pin = audioInIndex(*d.callee);
    if (pin == graph::kNone) continue;
    const PortRef in{b.calls[k], static_cast<uint16_t>(pin)};
    for (graph::WireIndex x = 0; x < p.wireCount(); ++x)
      if (p.wire(x).to == in) {
        const PortRef sum = p.wire(x).from;
        p.disconnect(x);
        p.connect(lanesMerged(b, sum, n, d.device->id), in);
        break;
      }
  }
}

void finishMasks(Build& b) {
  if (b.maskPass.empty()) return;
  graph::Patch& p = b.ir.patch();
  std::vector<PortRef> src(b.maskPass.size(), kPending);
  for (graph::WireIndex x = 0; x < p.wireCount(); ++x) {
    const graph::Wire& w = p.wire(x);
    for (size_t i = 0; i < b.maskPass.size(); ++i)
      if (w.to.node == b.maskPass[i].call && w.to.port == b.maskPass[i].pin) src[i] = w.from;
  }
  for (size_t i = 0; i < b.maskPass.size(); ++i)
    if (src[i].node != graph::kNone)
      for (const NodeIndex ch : b.maskPass[i].picks) p.connect(src[i], PortRef{ch, 0});
}

// A lowered device's output `port`. IG.1-2: a voice context's main output is its summed voices; a
// remote placeholder's is the context's output imported from its host (`in v<device>`). FD.5: a masked module's main
// output is its mask's (maskDevice).
PortRef outOf(Build& b, uint32_t k, uint16_t port) {
  const LDev& d = b.td[k];
  if (port == 0 && k < b.maskOut.size() && b.maskOut[k].node != graph::kNone) return b.maskOut[k];
  if (d.remote) {
    if (b.ctxOut[k].node == graph::kNone) {
      constexpr graph::PortType kRoute = graph::portType(graph::Kind::Infer, graph::Rate::Audio, graph::Poly::Global, graph::kWidthInfer);
      b.ctxOut[k] = b.ir.input(remotePortName(d.device->id), b.c0(), nodeIdFor(NodeRole::Device, d.device->id.value, 14), kRoute);
    }
    return b.ctxOut[k];
  }
  if (port == 0 && isContextGroup(d) && b.ctxOut[k].node != graph::kNone) return b.ctxOut[k];
  return PortRef{b.calls[k], port};
}

// FD.2: the width a chain goes on with after callee `c`'s first `out` of declared width `w`. A group's `y` and a
// switched-off block's pass-through declare none (a lane cable passes them: any width), yet the chain treats what
// leaves them as "may be stereo", as while they were declared stereo: never packed again into a stereo input.
uint16_t chainWidthAfter(const graph::Patch& c, uint16_t w) noexcept {
  if (w != graph::kWidthInfer) return w;
  return isGroupPatch(c) || c.name().starts_with("pass__") ? graph::kWidthStereo : w;
}

// One audio effect of a chain (a call), wired after `x` (declared width `width`).
PortRef effectCall(Build& b, uint32_t k, PortRef x, uint16_t& width) {
  const LDev& d = b.td[k];
  // The first non-const `in` (its port index = its ordinal among the callee's `in`s) and the first `out`.
  uint32_t inPort = 0, ordinal = 0;
  uint16_t inWidth = 0, outW = 0;
  bool haveIn = false, haveOut = false;
  for (graph::NodeIndex v = 0; v < d.callee->nodeCount(); ++v) {
    const graph::Node& nd = d.callee->node(v);
    if (nd.kind == graph::NodeKind::Input) {
      if (!haveIn && d.callee->outputType(v, 0).rate != graph::Rate::Const) {
        haveIn = true;
        inPort = ordinal;
        inWidth = d.callee->outputType(v, 0).width;
      }
      ++ordinal;
    } else if (nd.kind == graph::NodeKind::Output && !haveOut) {
      haveOut = true;
      outW = chainWidthAfter(*d.callee, d.callee->inputType(v, 0).width);
    }
  }
  const uint32_t id = d.device->id.value;
  if (x.node != graph::kNone && width == graph::kWidthMono && inWidth == graph::kWidthStereo)  // a mono signal into a stereo input
    x = b.ir.atom("pack", {x, x}, nodeIdFor(NodeRole::Device, id, 1), 2);
  // A stereo signal into a chain meta device whose output is declared mono (ChainAudio: its chain input takes any
  // width — a stereo signal would reach a mono `out` inside its expansion, which the compiler refuses: bug report
  // 2026-11-01_12-15-15): the mid, (l + r) / 2. Mono signals pass as before. (BR.K: the Envelope and the Wavetable
  // declare their `out` of the inferred width: a stereo signal passes them per channel; outW is then kWidthInfer.)
  // (A lane cable was merged to stereo first: chainOf.)
  if (x.node != graph::kNone && haveIn && width == graph::kWidthStereo && inWidth == graph::kWidthInfer && outW == graph::kWidthMono &&
      isMetaDevice(*d.device)) {
    const PortRef l = b.ir.atom("channel", {x, b.c0()}, nodeIdFor(NodeRole::Device, id, 2));
    const PortRef r = b.ir.atom("channel", {x, b.c1()}, nodeIdFor(NodeRole::Device, id, 3));
    x = b.ir.atom("mul", {b.ir.atom("add", {l, r}, nodeIdFor(NodeRole::Device, id, 4)), b.ir.konst(0.5, kCHalf)},
                  nodeIdFor(NodeRole::Device, id, 5));
    width = graph::kWidthMono;
  }
  // BR.Z2 (lower.h "Lane cables" FAN): the main-path link into this block is a stereo cable where lanes are expected
  // (a Matrix of N on the path, a block a lane cable also reaches): fanned out. (The device's mid slots: a block that
  // takes a mid has a fixed width and is never fanned into.)
  if (x.node != graph::kNone && haveIn && b.path != nullptr)
    if (const int32_t i = b.path->indexOf(d.device->id); i >= 0 && static_cast<size_t>(i) < b.path->links.size())
      if (const WireId link = b.path->links[static_cast<size_t>(i)]; b.fanOf(link) != 0)
        x = b.laneCable(link) ? lanesTwice(b, x, link)
                              : fanOut(b, x, b.fanOf(link), nodeIdFor(NodeRole::Device, id, 2), nodeIdFor(NodeRole::Device, id, 3),
                                       nodeIdFor(NodeRole::Device, id, 4), nodeIdFor(NodeRole::Device, id, 5));
  const graph::NodeIndex c = callDevice(b.ir, d, b.wp);
  b.calls[k] = c;
  // TMM.10-fix1: a device without an audio `in` (an unplugged chain meta device) takes nothing: the signal so far ends
  // there (its first pin is a param).
  if (haveIn && x.node != graph::kNone) {
    b.ir.patch().connect(x, PortRef{c, static_cast<uint16_t>(inPort)});  // (IG.1-2: kPending: the default)
    if (b.wireEnds != nullptr && b.path != nullptr)  // WI.2: the main-path link into this block
      if (const int32_t i = b.path->indexOf(d.device->id); i >= 0 && static_cast<size_t>(i) < b.path->links.size())
        b.wireEnd(b.path->links[static_cast<size_t>(i)], x, c, b.path->links[static_cast<size_t>(i)].value);
  }
  maskDevice(b, k);  // FD.5
  mixDevice(b, k);   // BR21.B
  x = outOf(b, k, 0);
  if (outW != graph::kWidthInfer) width = outW;
  else if (inWidth == graph::kWidthStereo) width = graph::kWidthStereo;
  return x;
}

uint16_t outWidth(const graph::Patch& callee) noexcept;

PortRef playGroup(Build& b, uint32_t k, uint16_t& width);  // (below)

// IG.1-2: a meta module heading a MIDI track's path outside every voice context: what its chain input reads of the
// notes — the newest note's signal of the input's meaning (a frequency its Hz, a phase its phase, a gate its gate;
// nothing for any other input: kPending, the input keeps its default).
PortRef newestNote(Build& b, uint32_t k) {
  const LDev& d = b.td[k];
  const meta::Type* t = meta::findType(metaDeviceType(*d.device));
  const int32_t i = t != nullptr ? metaChainInput(*d.device, *t) : -1;
  if (i < 0) return kPending;
  const meta::Reads r = t->inputs[static_cast<size_t>(i)].reads;
  auto id = [&](uint32_t s) { return nodeIdFor(NodeRole::TuningNode, d.device->id.value, s); };
  PortRef s;
  if (r == meta::Reads::Frequency || r == meta::Reads::Phase) {
    s = b.tunedHz.node != graph::kNone ? b.tunedHz : b.ir.atom("voice.hz", {}, id(0));
    if (r == meta::Reads::Phase) s = b.ir.atom("phasor", {s}, id(1));
  } else if (r == meta::Reads::Gate) {
    s = b.ir.atom("gate_to_real", {b.ir.atom("voice.gate", {}, id(2))}, id(3));
  } else {
    return kPending;
  }
  return b.ir.atom("voice_last", {s}, id(4));
}
// MX.5 (lower.h "Aligned cables"): the path's signal into top-level block k, when that block's cables are an aligned
// set: probed, and through a `latency` whose frames the compiler sets (0 here: a wire after optimise()).
PortRef alignedChainInput(Build& b, uint32_t k, PortRef x) {
  const uint32_t id = b.td[k].device->id.value;
  if (b.wp == nullptr || x.node == graph::kNone || b.wp->alignChain.count(id) == 0) return x;
  const auto [at, fresh] = b.alignAt.try_emplace(id, static_cast<uint32_t>(b.align.size()));
  if (fresh) b.align.emplace_back();
  graph::AlignCable c;
  c.at = b.ir.idOf(x.node);
  c.output = x.port;
  const PortRef frames = b.ir.konst(0.0, b.ir.pooledId());
  c.delay = b.ir.idOf(frames.node);
  b.align[at->second].cables.push_back(c);
  return b.ir.atom("latency", {x, frames}, nodeIdFor(NodeRole::Device, id, kDAlign));
}
// The devices of a list from `first` on, wired left → right after `x` (declared width `width`).
PortRef chainOf(Build& b, std::span<const uint32_t> list, size_t first, PortRef x, uint16_t& width) {
  for (size_t i = first; i < list.size(); ++i) {
    const uint32_t k = list[i];
    const LDev& d = b.td[k];
    if (d.remote) {  // IG.1-2: a voice context lowered in its source's patch: its output, imported
      x = outOf(b, k, 0);
      width = graph::kWidthStereo;
      continue;
    }
    // IG.1-2: a voice context's block (an instrument group): its voices, summed; what reached it in the series is
    // dropped (its input is the notes).
    if (d.plays) {
      x = playGroup(b, k, width);
      continue;
    }
    if (d.notesIn) {
      x = effectCall(b, k, newestNote(b, k), width);
      continue;
    }
    // BR25.A (lower.h "Lane cables" MERGE): the main-path link into this block is a lane cable, and it takes one signal.
    if (const int32_t at = b.path != nullptr ? b.path->indexOf(d.device->id) : -1;
        x.node != graph::kNone && at >= 0 && static_cast<size_t>(at) < b.path->links.size())
      if (const WireId link = b.path->links[static_cast<size_t>(at)]; b.mergeOf(link) != 0) {
        x = mergeCable(b, x, link, b.mergeOf(link));
        width = graph::kWidthStereo;
      }
    x = effectCall(b, k, alignedChainInput(b, k, x), width);
  }
  return x;
}

// The width of a callee's first `out`.
uint16_t outWidth(const graph::Patch& callee) noexcept {
  for (graph::NodeIndex v = 0; v < callee.nodeCount(); ++v)
    if (callee.node(v).kind == graph::NodeKind::Output) return chainWidthAfter(callee, callee.inputType(v, 0).width);
  return graph::kWidthInfer;
}

// TX.scope-sound: the ordinal (among the callee's `in`s) of the input whose port drives the callee's first `out` with
// nothing in between — the callee passes that input through unchanged (the analysers: Oscilloscope, Spectrum,
// Spectrogram; a switched-off device's pass__ patch; any patch `out = in`) — or kNone.
uint32_t passThroughInput(const graph::Patch& callee) noexcept {
  NodeIndex out = graph::kNone;
  for (NodeIndex v = 0; v < callee.nodeCount() && out == graph::kNone; ++v)
    if (callee.node(v).kind == graph::NodeKind::Output) out = v;
  if (out == graph::kNone) return graph::kNone;
  NodeIndex src = graph::kNone;
  for (const graph::Wire& w : callee.wires())
    if (w.to.node == out && w.to.port == 0) {
      if (src != graph::kNone) return graph::kNone;
      src = w.from.node;
    }
  if (src == graph::kNone || callee.node(src).kind != graph::NodeKind::Input) return graph::kNone;
  uint32_t ordinal = 0;
  for (NodeIndex v = 0; v < src; ++v)
    if (callee.node(v).kind == graph::NodeKind::Input) ++ordinal;
  return ordinal;
}

// IG.1-2 (lower.h "Voice contexts"): an instrument group's voices. Its call (GroupNotes) gives the notes at In and passes
// Out per voice as `y`; Out's per-note terms are summed over the voices, its single-signal terms added once after that.
// The voices END when every ENDER is done: the device whose output alone reaches Out (followed back through pass-
// throughs: TX.scope-sound) when it decides its voices' end — a meta type marked voiceEnd (the Envelope). Without an
// ender that reaches Out, the voices get the 5 ms linear release after note-off (kMetaReleaseSeconds) on Out, and that
// decides. The enders' `done`s are wired once the members are called (finishGroups).
// The index of a callee's `out` named "done" (kNone: none).
uint32_t doneOutput(const graph::Patch& callee) noexcept {
  uint32_t o = 0;
  for (NodeIndex q = 0; q < callee.nodeCount(); ++q)
    if (callee.node(q).kind == graph::NodeKind::Output) {
      if (callee.nodeName(q) == "done") return o;
      ++o;
    }
  return graph::kNone;
}
// BR.C (bug 2026-11-19_20-08-09: "if anything goes after the envelope it breaks the envelope release"): the enders
// BEHIND Out — the voiceEnd members (with their `done`) that a per-note signal reaches Out from, through any blocks (an
// EQ, a fold, a Math module, a nested group), found back from Out's per-note terms along the signal inputs of per-note
// members (not params: an Envelope modulating a cutoff does not shape the note's amplitude; not behind an ender: it
// gates what feeds it). An Envelope is the note's amplitude wherever it sits, so these decide when the release ramp
// starts (playGroup). Signal derived: nothing per type but Type::voiceEnd. SI.4: through members that run once too (an
// Envelope → Stereo Imager → Out: the Imager's single signal is Out's single-signal term).
std::vector<std::pair<uint32_t, uint16_t>> endersBehind(const Build& b, uint32_t k) {
  std::vector<std::pair<uint32_t, uint16_t>> found;
  std::vector<uint8_t> seen(b.td.size(), 0);
  std::vector<uint32_t> todo{k};
  const std::span<const uint32_t> into = b.wp->wiresInto(b.node);
  // A block a per-note signal comes from: an ender (found), else one to follow back.
  auto reached = [&](uint32_t from) {
    const LDev& d = b.td[from];
    if (seen[from] != 0 || d.callee == nullptr) return;
    seen[from] = 1;
    // SI.4: a member that runs once (the Stereo Imager's EQ: the voices summed into it) is followed through: an
    // Envelope before it still shapes each note, so its release still decides when the voice ends.
    const meta::Type* t = d.voice && isMetaDevice(*d.device) ? meta::findType(metaDeviceType(*d.device)) : nullptr;
    const uint32_t o = t != nullptr && t->voiceEnd ? doneOutput(*d.callee) : graph::kNone;
    if (o != graph::kNone) found.emplace_back(from, static_cast<uint16_t>(o));
    else todo.push_back(from);
  };
  // BR22.C: a member's per-note signal that leaves the group past Out (its cable straight into the mixer or a block
  // outside) sounds like Out's: its Envelope decides the release too.
  std::unordered_map<uint32_t, uint32_t> groupOf;
  for (const LDev& d : b.td.devs) groupOf.emplace(d.device->id.value, d.device->group.value);
  auto inside = [&](uint32_t dev) {
    uint32_t at = b.td[dev].device->group.value;
    for (uint32_t guard = 0; at != 0 && guard < kMaxGroupDepth; ++guard) {
      if (at == b.td[k].device->id.value) return true;
      const auto it = groupOf.find(at);
      at = it != groupOf.end() ? it->second : 0;
    }
    return false;
  };
  for (const LWire& w : b.wp->wires)
    if (w.input && w.reduce && !w.fromTrack && w.notes == nullptr && w.fromNode == b.node && w.fromDev != k && w.fromDev < b.td.size() &&
        inside(w.fromDev) && (w.toMixer || w.toNode != b.node || w.toDev >= b.td.size() || (w.toDev != k && !inside(w.toDev))))
      reached(w.fromDev);
  while (!todo.empty()) {
    const uint32_t dev = todo.back();
    todo.pop_back();
    for (const uint32_t wi : into) {
      const LWire& w = b.wp->wires[wi];
      // DR.1: a single signal BROADCAST into a nested group's Out terminal is followed too — a rack chain inside the
      // group (instrument → [voices summed] → Mixer → the chain's Out): its Envelope is still each note's amplitude.
      const bool intoOut = dev != k && w.wire->param == kGroupOutPort;
      if (w.toDev != dev || !w.input || (w.broadcast && !intoOut) || w.toMixer || w.fromTrack || w.notes != nullptr ||
          w.fromNode != b.node || w.fromDev == k || (dev == k && w.wire->param != kGroupOutPort))
        continue;
      reached(w.fromDev);
    }
  }
  return found;
}
PortRef playGroup(Build& b, uint32_t k, uint16_t& width) {
  const LDev& g = b.td[k];
  const uint32_t gid = g.device->id.value;
  const NodeIndex call = callDevice(b.ir, g, b.wp);
  b.calls[k] = call;
  const PortRef y{call, 0};
  auto tid = [&](uint32_t s) { return nodeIdFor(NodeRole::TuningNode, gid, s); };
  auto sid = [&](uint32_t s) { return nodeIdFor(NodeRole::SendInput, gid, s); };
  // The one lowered wire into an input of `dev` that `match` picks: from a device of this patch, not a note, not delayed,
  // not a single-signal term.
  auto feeder = [&](uint32_t dev, auto match) -> const LWire* {
    const LWire* one = nullptr;
    uint32_t count = 0;
    for (const uint32_t wi : b.wp->wiresInto(b.node))
      if (const LWire& w = b.wp->wires[wi]; w.toDev == dev && w.input && !w.outGlobal && match(w)) {  // (per-note terms)
        ++count;
        one = &w;
      }
    if (count != 1 || one->fromNode != b.node || one->notes != nullptr || one->delayed || one->fromTrack || one->outGlobal)
      return nullptr;
    return one;
  };
  GroupEnd end;
  end.group = k;
  // What reaches Out, through pass-throughs (TX.scope-sound). GU.9: every per-note term into Out is a branch (a rack's
  // parallel chains); the voices are ended by the enders when every branch reaches one.
  std::vector<uint32_t> lasts;
  bool allEnd = true;
  {
    std::vector<const LWire*> heads;
    for (const uint32_t wi : b.wp->wiresInto(b.node))
      if (const LWire& w = b.wp->wires[wi]; w.toDev == k && w.input && !w.outGlobal && w.wire->param == kGroupOutPort) heads.push_back(&w);
    if (heads.empty()) allEnd = false;
    for (const LWire* in : heads) {
      if (in->fromNode != b.node || in->notes != nullptr || in->delayed || in->fromTrack) in = nullptr;
      uint32_t last = graph::kNone;
      for (size_t guard = 0; in != nullptr && guard <= 2 * b.td.size() + 2; ++guard) {
        if (in->fromDev == k || in->fromPort != 0) break;  // the group's own In (the notes: nothing of its own ends them)
        const uint32_t cur = in->fromDev;
        const LDev& d = b.td[cur];
        const uint32_t pt = passThroughInput(*d.callee);
        if (pt == graph::kNone) {
          last = cur;
          break;
        }
        in = feeder(cur, [pt](const LWire& w) { return w.toPin == pt; });
      }
      if (last == graph::kNone) {
        allEnd = false;
        continue;
      }
      if (std::find(lasts.begin(), lasts.end(), last) == lasts.end()) lasts.push_back(last);
    }
  }
  bool ended = allEnd && !lasts.empty();
  width = lasts.empty() ? graph::kWidthStereo : graph::kWidthMono;  // (GroupNotes' y: declared stereo)
  for (const uint32_t last : lasts) {
    const LDev& d = b.td[last];
    const meta::Type* t = isMetaDevice(*d.device) ? meta::findType(metaDeviceType(*d.device)) : nullptr;
    const uint32_t o = doneOutput(*d.callee);
    if (o != graph::kNone && t != nullptr && t->voiceEnd) end.dones.emplace_back(last, static_cast<uint16_t>(o));
    else ended = false;
    // BR.K: an output of the inferred width (an Envelope after a stereo Sampler) may be stereo: counted as stereo (the
    // safe side: a mono signal taken for stereo only skips a pack, and its mid is itself; a stereo one taken for mono
    // would be packed to four channels).
    if (outWidth(*d.callee) != graph::kWidthMono) width = graph::kWidthStereo;
  }
  if (!ended) {
    end.dones.clear();
    end.behind = endersBehind(b, k);
  }
  bool voiceTerms = false;
  for (const uint32_t wi : b.wp->wiresInto(b.node)) {
    const LWire& w = b.wp->wires[wi];
    if (w.toDev != k || w.toMixer || w.wire->param != kGroupOutPort) continue;
    voiceTerms = voiceTerms || !w.outGlobal;
  }
  PortRef v = y;
  if (!ended) {  // TMM.10: the declick release after note-off, and the voice's end (with nothing per note: its end only)
    const PortRef gate = b.ir.atom("voice.gate", {}, tid(0));
    const PortRef step = b.ir.atom("div", {b.ir.konst(1.0 / kMetaReleaseSeconds, kRelRate), b.ir.atom("sr", {}, tid(1))}, tid(2));
    const PortRef prev = b.ir.atom("z1", {kPending}, tid(3));
    const PortRef down = b.ir.atom("max", {b.ir.atom("sub", {prev, step}, tid(4)), b.c0()}, tid(5));
    const PortRef notGate = b.ir.atom("not", {gate}, tid(8));
    // BR.C: with Envelopes behind Out (a block after them), the ramp holds 1 until they are all done (their release
    // is the note's; the ramp only declicks what still sounds then); finishGroups wires their `done`s.
    PortRef hold = gate, released = notGate;
    if (!end.behind.empty()) {
      const PortRef notDone = b.ir.atom("not", {kPending}, tid(11));
      hold = b.ir.atom("or", {gate, notDone}, tid(12));
      released = b.ir.atom("not", {hold}, tid(13));
      end.held = PortRef{notDone.node, 0};
      end.notGate = notGate;
    }
    const PortRef env = b.ir.atom("select", {hold, b.c1(), down}, tid(6));
    b.ir.patch().connect(env, PortRef{prev.node, 0});
    if (voiceTerms) v = b.ir.atom("mul", {y, env}, tid(7));
    b.rampEnv[gid] = env;
    end.ramp = b.ir.atom("and", {released, b.ir.atom("le", {env, b.c0()}, tid(9))}, tid(10));
  }
  const std::span<const uint32_t> into = b.wp->wiresInto(b.node);
  const bool globals = std::any_of(into.begin(), into.end(), [&](uint32_t wi) {
    const LWire& w = b.wp->wires[wi];
    return w.toDev == k && w.outGlobal;
  });
  // (No per-note term: nothing to sum — Out is its single-signal terms, added to −0, exact.)
  PortRef x = voiceTerms ? b.ir.atom("voice_sum", {v}, sid(0)) : b.ir.konst(-0.0, kCFreeZero);
  if (globals) {
    x = b.ir.atom("add", {x, kPending}, sid(1));
    b.outGlobalPin[k] = PortRef{x.node, 1};
  }
  if (!voiceTerms && !globals) x = b.c0();
  b.ctxOut[k] = x;
  b.ends.push_back(std::move(end));
  return x;
}

// IG.1-2: every instrument group's end, once its members are called: the AND of its enders' `done`s (and its release
// ramp's), one term of the track's `done`.
void finishGroups(Build& b) {
  for (const GroupEnd& e : b.ends) {
    PortRef done = e.ramp;
    uint32_t s = 2;  // (NodeRole::SendInput slots 2 … 15 of the group: its first 14 ANDs)
    // DR.1: a group with more enders (a Drum Sampler: 16 pads, an Envelope each) keys each further AND on the ENDER's
    // own id (NodeRole::Device, kDDone: a context's slot in voiceDone, and an ender — a native engine — is no context).
    const uint32_t gid = b.td[e.group].device->id.value;
    auto andId = [&](uint32_t member) {
      return s < kEntityNodeSlots ? nodeIdFor(NodeRole::SendInput, gid, s++) : nodeIdFor(NodeRole::Device, b.td[member].device->id.value, kDDone);
    };
    if (e.held.node != graph::kNone) {  // BR.C: the enders behind Out, all done (none called: the note-off alone)
      PortRef all{graph::kNone, 0};
      for (const auto& [m, o] : e.behind) {
        if (b.calls[m] == graph::kNone) continue;
        const PortRef d{b.calls[m], o};
        all = all.node == graph::kNone ? d : b.ir.atom("and", {all, d}, andId(m));
      }
      b.ir.patch().connect(all.node == graph::kNone ? e.notGate : all, e.held);
    }
    for (const auto& [m, o] : e.dones) {
      if (b.calls[m] == graph::kNone) continue;
      const PortRef d{b.calls[m], o};
      done = done.node == graph::kNone ? d : b.ir.atom("and", {done, d}, andId(m));
    }
    voiceDone(b, done, b.td[e.group].device->id.value);
  }
}

// ---- Modulation wires in a track patch (T4.7; lower.h "Modulation wires") ---------------------------------------------

// NodeRole::Wire slots: a wire's own nodes, then (from kWTarget) the nodes of the param it modulates.
enum WireK : uint32_t {
  kWAmount, kWIn, kWExport, kWChannel, kWReduce, kWDelay, kWTerm, kWSum,
  kWNote, kWNoteReal,  // TMM.10-fix2: a note source's voice terminal, its bool → real (TX.bool-real: a bool output's)
  kWMidL, kWMidR, kWMidAdd, kWMid,  // TX.groups: a wide signal into a meta module's input: its mid
  kWOwn14,  // MX.5: an aligned cable's latency
  kWNotePhase,  // TX.all-free-fix1: a notes cable into a phase input: phasor of the note's Hz
  kWTarget = 16,
  // SM.3: a gate input's conversion (keyed by its first wire: a wire into an input has no param site, so these slots are
  // free): what it read before as a real, and the sum > 0.
  kWGateIn = kWTarget, kWGate = kWTarget + 1,
};
// A driven param's nodes (keyed by its first wire: kWTarget + k; GU.1: a site no wire reaches by its lowest automation
// lane (an entity id like a wire's: NodeRole::Wire, kWTarget + k)): the knob, the sum, the curve atom and the stages
// after it.
enum TargetK : uint32_t {
  kTKnob, kTAdd, kTCurve,
  // the added stage's nodes (keyed by the stage's first wire): TX.patching's units law, GU.1's add-in-units stage
  kTUAdd, kTUClip, kTURoundAdd, kTUFloor, kTURoundMul, kTURoundStep,
  kTUConv,  // GU.1: the output conversion after an add-in-units stage (db_to_gain)
  // AQ.8: the ring (lower.h "Modulation wires", ring): how far the wires moved the control, its first lane (FD.2: a
  // control a lane cable drives), the newest voice's (bug-mod-ghost; a global value: an alias), the ring's slot, the tap
  kTMoved, kTMovedLane, kTMovedVoice, kTRingSlot, kTRing,
};
static_assert(static_cast<uint32_t>(kWTarget) + static_cast<uint32_t>(kTRing) < kWireNodeSlots, "a wire's nodes fit its NodeRole::Wire slots");
// FZ.6: the solo gate of a Send node's cable, a param of the return's patch.
std::string busGateName(const Wire& w) { return "sendGate" + std::to_string(w.id.value); }
static_assert(kWNote == 8, "mergeCable (above) names the slot by number");
// MD.1: a Depth wire's normalisation (wire_depth.h) — it ends on a param, never an input, so the mid slots (an input's)
// are free: its scale and offset params, each times its depth (param rate), then one muladd with the source (kWTerm).
constexpr double kDepthMapLimit = 1.0e9;  // |scale|, |offset| (a source range down to 1e-9 wide)
constexpr uint32_t kWDepthScale = kWMidL, kWDepthOffset = kWMidR, kWDepthGain = kWMidAdd, kWDepthBias = kWMid;

std::string_view reducerAtom(WireReducer r) noexcept {
  switch (r) {
    case WireReducer::Sum: return "voice_sum";
    case WireReducer::Last: return "voice_last";
    case WireReducer::Highest: return "voice_highest";
    case WireReducer::Lowest: return "voice_lowest";
    case WireReducer::Loudest: return "voice_loudest";
  }
  return "voice_sum";
}

// BR.K (2026-11-28_00-42-09): whether a wide signal reaches meta device `d`'s inputs as its mid (l + r) / 2: a meta
// module whose first output has a FIXED width (Noise: mono; the Sampler: stereo, its inputs control values). One whose
// outputs take their width from what it reads (Envelope, Wavetable, the analysers: OutputSpec kWidthInfer) processes
// every channel, so a stereo Sampler stays stereo through the rest of an instrument group. Read from the callee's
// declaration: nothing per type.
bool takesMid(const LDev& d) noexcept {
  return isMetaDevice(*d.device) && !d.bypass && d.callee != nullptr && declaredOutWidth(*d.callee, 0) != graph::kWidthInfer;
}

// A param whose value the track patch builds (instead of leaving the call's pin unconnected): a modulated param
// (T4.7) or an automated one (GU.1).
struct Site {
  uint32_t dev = 0;
  std::string name;
  const graph::ParamDecl* decl = nullptr;
  std::vector<PortRef> pins;            // the inputs it feeds
  std::vector<const LWire*> wires;      // modulation into it, in id order
  uint32_t lane = 0;                    // GU.1: the lowest automation lane on it (0: none)
  bool resolved = false;
  PortRef value = kPending;
};

// The wires of plan node `node` (its outgoing cross-track wires: root exports m<wire>), then every param the patch
// builds (modulated, automated), each connected to its pins. Each modulated param is listed in `taps` (graph track
// `track`).
void lowerSites(Build& b, uint32_t node, uint32_t track, const WirePlan& wp, std::vector<ModulationTap>* taps,
                std::vector<CurveSite>* curves) {
  Ir& ir = b.ir;
  const TrackDevs& td = b.td;
  auto wid = [](const LWire& w, uint32_t k) { return nodeIdFor(NodeRole::Wire, w.wire->id.value, k); };
  // Whether cable `w` into a control on its own track brings every channel (lower.h "Lane cables" CONTROLS).
  auto perChannel = [&](const LWire& w) {
    return w.fromNode == w.toNode && (b.laneCable(w.wire->id) || (w.toDev < td.size() && stereoValueBlock(*td[w.toDev].device)));
  };
  // The source of a wire in this patch: its export's first channel (TMM.10-fix2: or the note output's voice terminal:
  // "hz" the tuned pitch, a bool as 0 / 1), reduced over the voices when it leaves them. TX.bool-real: a bool output is
  // its 0 / 1 too, converted here, before the reducer (summed as a gate is), so a wire across tracks carries a real
  // (graph::infer would convert it at a real input of this patch anyway; a bus into another unit's real `in` not).
  auto source = [&](const LWire& w) {
    PortRef s;
    // BR25.A (lower.h "Lane cables" MERGE): into an input that takes one stereo signal, a lane cable is merged first of
    // all, so that whatever follows (the mid, the voices' sum, a cable to another track, a delay) runs on two channels.
    const uint16_t merge = w.input ? b.mergeOf(w) : uint16_t{0};
    auto from = [&] {
      const PortRef y = outOf(b, w.fromDev, w.fromPort);
      return merge != 0 ? mergeCable(b, y, w.wire->id, merge) : y;
    };
    if (w.fromTrack) {  // TX.all-free: the track's own signal (every channel into an input, else its first)
      // (DY.2: into another track only into its mixer or a signal input — a sidechain; a param's `_add` takes the first)
      const bool all = w.input && (w.fromNode == w.toNode || w.toMixer || w.toRecord || w.signalIn);
      s = all ? b.sourceX : ir.atom("channel", {b.sourceX, b.c0()}, wid(w, kWChannel));
      // Into a meta module's input: its mid, as from any wide source (below); a track's silent source (a return no send
      // reaches: the constant 0) is mono already. (Across tracks the target's patch takes the mid: `arriving`.)
      if (w.input && !w.toMixer && w.fromNode == w.toNode && takesMid(td[w.toDev]) && !(b.sourceX == b.c0())) {
        const PortRef l = ir.atom("channel", {s, b.c0()}, wid(w, kWMidL));
        const PortRef r = ir.atom("channel", {s, b.c1()}, wid(w, kWMidR));
        s = ir.atom("mul", {ir.atom("add", {l, r}, wid(w, kWMidAdd)), ir.konst(0.5, kCHalf)}, wid(w, kWMid));
      }
    } else if (w.notes != nullptr) {
      if (w.notes->port == "hz" && b.tunedHz.node != graph::kNone) s = b.tunedHz;
      else s = ir.atom(w.notes->atom, {}, wid(w, kWNote));
      if (w.notes->boolean) s = ir.atom("gate_to_real", {s}, wid(w, kWNoteReal));
      if (w.phase) s = ir.atom("phasor", {s}, wid(w, kWNotePhase));  // TX.all-free-fix1: the note's phase
    } else if (w.toMixer || w.toRecord || crossSidechain(w)) {
      s = from();  // TX.all-free-fix1: into another track's mixer (DY.2: or a signal input there; RT.2: an Audio In): every channel
    } else if (w.input && w.fromNode == w.toNode) {
      s = from();  // TX.patching: into an input on its own track, every channel
      // TX.groups: a meta module with a fixed-width output takes a signal of more channels (or of a width only inference
      // knows: a group's In terminal) as the mid (l + r) / 2 — the chain's rule (effectCall; BR.K: takesMid). On a
      // mono signal the mid is the signal itself, bit for bit (x + x is exact, × 0.5 too).
      // (TX.groups-fix1: not into a switched-off device's pass-through, which passes every channel on.)
      // FD.2 (lower.h "Lane cables"): not of lanes that are not merged (into a control's added input): they reach the
      // engine as they are, and inference refuses them at its fixed-width output (the cable is cut with its reason).
      if (takesMid(td[w.toDev]) && !b.lanesStay(w) && declaredOutWidth(*td[w.fromDev].callee, w.fromPort) != graph::kWidthMono) {
        const PortRef l = ir.atom("channel", {s, b.c0()}, wid(w, kWMidL));
        const PortRef r = ir.atom("channel", {s, b.c1()}, wid(w, kWMidR));
        s = ir.atom("mul", {ir.atom("add", {l, r}, wid(w, kWMidAdd)), ir.konst(0.5, kCHalf)}, wid(w, kWMid));
      }
    } else if (perChannel(w)) {
      // FD.2 (lower.h "Lane cables"): a lane cable into a control on its own track: every lane (the control is per lane;
      // across tracks the wire carries its first lane, as a stereo one its left); a stereo one into a stereo control.
      s = from();
      if (const uint16_t fan = b.fanOf(w.wire->id); fan != 0)  // BR25.A2 (pooled ids: a depth cable has its scale in the mid slots)
        s = b.laneCable(w.wire->id) ? lanesTwice(b, s, w.wire->id) : fanOut(b, s, fan);
    } else {
      s = ir.atom("channel", {from(), b.c0()}, wid(w, kWChannel));
    }
    if (merge == 0 && !w.fromTrack && w.notes == nullptr && td[w.fromDev].callee != nullptr && boolOutput(*td[w.fromDev].callee, w.fromPort))
      s = ir.atom("gate_to_real", {s}, wid(w, kWNoteReal));
    if (w.reduce) {
      // SI.4: summed into a member of its own instrument group that runs once (or that group's Out, a single-signal
      // cable), a voice's signal fades with the group's release ramp first: what the voice gives ends with the voice,
      // declicked, as its per-note terms at Out do (without it the sum would drop the voice in one step).
      if (w.reducer == WireReducer::Sum && !w.fromTrack && w.notes == nullptr && w.toDev != graph::kNone &&
          w.fromNode == w.toNode && b.lib != nullptr && td[w.fromDev].voice &&
          b.lib->controls.count(td[w.fromDev].device->id.value) == 0)  // (a control is no voice's: never faded)
        if (const VoiceContext* c = b.lib->memberContext(td[w.fromDev].device->id); c != nullptr)
          if (const DeviceId to = td[w.toDev].device->id; to == c->block->id || b.lib->memberContext(to) == c)
            if (const auto e = b.rampEnv.find(c->block->id.value); e != b.rampEnv.end())
              s = ir.atom("mul", {s, e->second}, ir.pooledId());  // (stateless: no state key; every wire slot is taken)
      // BR22.C: a pitch is the newest note's (the sum of a chord's Hz is no pitch).
      const bool pitch = w.pitch || (w.notes != nullptr && w.notes->pitch);
      s = ir.atom(reducerAtom(pitch && w.reducer == WireReducer::Sum ? WireReducer::Last : w.reducer), {s}, wid(w, kWReduce));
    } else if (w.broadcast) {  // IG.1-2: one value for every voice (−0 added: exact)
      s = ir.atom("add", {s, ir.konst(-0.0, kCFreeZero)}, wid(w, kWReduce));
      ir.patch().setShared(s.node, true);
    }
    return s;
  };
  for (const uint32_t wi : wp.wiresOutOf(node))
    if (const LWire& w = wp.wires[wi]; w.toNode != node) ir.exportPort("m" + std::to_string(w.wire->id.value), source(w), wid(w, kWExport));

  // A wire's signal where its target is (this patch): built here, or arriving across tracks; through a z1 when it
  // closes a delay-free loop.
  auto arriving = [&](const LWire& w) {
    constexpr graph::PortType kAnyGlobal = graph::portType(graph::Kind::Real, graph::Rate::Infer, graph::Poly::Global, graph::kWidthMono);
    // DY.2: a sidechain (a signal input fed from another track) arrives with every channel, as a mixer route does; into
    // a meta module's input as its mid (the same-track rule; a mono signal's mid is itself, bit for bit).
    constexpr graph::PortType kRoute = graph::portType(graph::Kind::Infer, graph::Rate::Audio, graph::Poly::Global, graph::kWidthInfer);
    const std::string id = std::to_string(w.wire->id.value);
    PortRef src;
    if (w.fromNode == node) {
      src = source(w);
    } else if (crossSidechain(w)) {
      src = ir.input("m" + id, b.c0(), wid(w, kWIn), kRoute);
      if (takesMid(td[w.toDev]) && !b.lanesStay(w)) {
        const PortRef l = ir.atom("channel", {src, b.c0()}, wid(w, kWMidL));
        const PortRef r = ir.atom("channel", {src, b.c1()}, wid(w, kWMidR));
        src = ir.atom("mul", {ir.atom("add", {l, r}, wid(w, kWMidAdd)), ir.konst(0.5, kCHalf)}, wid(w, kWMid));
      }
    } else {
      src = ir.input("m" + id, b.c0(), wid(w, kWIn), kAnyGlobal);
    }
    if (w.delayed) src = ir.atom("z1", {src}, wid(w, kWDelay));  // closes a loop: 1 sample (SPEC §15 2026-10-24)
    // MX.5 (lower.h "Aligned cables"): a cable of an aligned set — its arrival probed; into a signal input through a
    // `latency` whose frames the compiler sets (0 here: a wire after optimise()).
    if (const auto al = wp.align.find(w.wire->id.value); al != wp.align.end() && src.node != graph::kNone) {
      const auto [at, fresh] = b.alignAt.try_emplace(al->second, static_cast<uint32_t>(b.align.size()));
      if (fresh) b.align.emplace_back();
      graph::AlignCable c;
      c.at = ir.idOf(src.node);
      c.output = src.port;
      if (w.signalIn) {
        const PortRef frames = ir.konst(0.0, ir.pooledId());
        c.delay = ir.idOf(frames.node);
        src = ir.atom("latency", {src, frames}, wid(w, kWOwn14));
      }
      b.align[at->second].cables.push_back(c);
    }
    // BR.Z2 (lower.h "Lane cables" FAN): a stereo cable into an input where lanes are expected: fanned out, last (its
    // z⁻¹ and its alignment run on two channels). The mid slots are free: a block that takes a mid is never fanned into.
    if (w.input && !w.toMixer && !w.toRecord && src.node != graph::kNone)
      if (const uint16_t fan = b.fanOf(w.wire->id); fan != 0)
        src = b.laneCable(w.wire->id) ? lanesTwice(b, src, w.wire->id)
                                      : fanOut(b, src, fan, wid(w, kWMidL), wid(w, kWMidR), wid(w, kWMidAdd), wid(w, kWMid));
    return src;
  };
  // TX.patching: wires into INPUTS (model.h "Modulation wires", the Add law): the input reads what it read before (the
  // chain's signal, when the chain feeds it) plus every wire into it, in id order; an input nothing drove takes the
  // wires alone (a free device's placeholder zero goes).
  {
    // PF.6: the node's input wires grouped by target (device, pin) in id order, and the single-signal terms by device
    // (one pass, not a scan of the node's wires per input).
    const std::span<const uint32_t> into = wp.wiresInto(node);  // this node's wires only (id order)
    std::unordered_map<uint64_t, std::vector<uint32_t>> byPin;  // (device, pin) → positions in `into`
    std::unordered_map<uint32_t, std::vector<uint32_t>> globalsTo;  // device → positions of its outGlobal wires
    for (uint32_t i = 0; i < into.size(); ++i) {
      const LWire& w = wp.wires[into[i]];
      if (w.outGlobal) globalsTo[w.toDev].push_back(i);
      else if (w.input && !w.toMixer) byPin[(static_cast<uint64_t>(w.toDev) << 16) | w.toPin].push_back(i);
    }
    std::vector<std::pair<uint32_t, uint16_t>> done;  // (device, pin) of the single-signal sums made
    // PF.6: the patch's wires by target pin, made at the first input (instead of a scan of the patch per input). Wires
    // added below go to new nodes or to inputs already summed, so the index stays exact for the inputs still to come.
    bool indexed = false;
    std::unordered_map<uint64_t, std::vector<graph::WireIndex>> wiresAt;
    auto pinKey = [](PortRef r) { return (static_cast<uint64_t>(r.node) << 16) | r.port; };
    for (uint32_t i = 0; i < into.size(); ++i) {
      const LWire& f = wp.wires[into[i]];
      if (!f.input || f.toMixer) continue;  // (TX.all-free: the mixer's wires are buildPatch's)
      const std::vector<uint32_t>* group = nullptr;  // the (device, pin)'s wires, when `f` is its first
      if (f.outGlobal) {
        const std::pair<uint32_t, uint16_t> key{f.toDev, f.toPin};
        if (std::find(done.begin(), done.end(), key) != done.end()) continue;
        done.push_back(key);
      } else {
        group = &byPin.at((static_cast<uint64_t>(f.toDev) << 16) | f.toPin);
        if (group->front() != i) continue;  // summed at its first wire
      }
      const PortRef pin{b.calls[f.toDev], f.toPin};
      // IG.1-2: the single-signal terms into an instrument group's Out: added once after the voices' sum (playGroup).
      if (f.outGlobal) {
        PortRef gsum = kPending;
        bool gfirst = true;
        for (const uint32_t j : globalsTo.at(f.toDev)) {
          if (j < i) continue;
          const LWire& w = wp.wires[into[j]];
          const PortRef src = arriving(w);
          gsum = gsum.node == graph::kNone ? src : ir.atom("add", {gsum, src}, wid(w, gfirst ? kWTerm : kWSum));
          gfirst = false;
        }
        if (b.outGlobalPin[f.toDev].node != graph::kNone) {
          ir.patch().connect(gsum, b.outGlobalPin[f.toDev]);
          for (const uint32_t j : globalsTo.at(f.toDev))
            if (j >= i) b.wireEnd(wp.wires[into[j]].wire->id, gsum, b.outGlobalPin[f.toDev].node, wp.wires[into[j]].wire->id.value);
        }
        continue;
      }
      if (pin.node == graph::kNone) continue;
      graph::Patch& p = ir.patch();
      PortRef sum = kPending;
      // The pin's first wire (the lowest index), taken off: what the input read before.
      if (!indexed) {
        indexed = true;
        for (graph::WireIndex x = 0; x < p.wireCount(); ++x) wiresAt[pinKey(p.wire(x).to)].push_back(x);
      }
      if (const auto at = wiresAt.find(pinKey(pin)); at != wiresAt.end() && !at->second.empty()) {
        auto first = std::min_element(at->second.begin(), at->second.end());
        const graph::WireIndex x = *first;
        const graph::WireIndex last = p.wireCount() - 1;
        const PortRef moved = p.wire(last).to;
        const PortRef from = p.wire(x).from;
        p.disconnect(x);  // (the last wire takes its index)
        at->second.erase(first);
        if (last != x)
          if (const auto m = wiresAt.find(pinKey(moved)); m != wiresAt.end())
            std::replace(m->second.begin(), m->second.end(), last, x);
        if (!(from == b.freeZero)) sum = from;
      }
      // SM.3: into a Bool input (a gate) the terms are reals: what it read before as its 0 / 1, the wires added, then
      // true where the sum is > 0.
      const bool gate = f.signalIn && td[f.toDev].callee != nullptr && boolInput(*td[f.toDev].callee, f.toPin);
      if (gate && sum.node != graph::kNone) sum = ir.atom("gate_to_real", {sum}, wid(f, kWGateIn));
      // TX.groups-fix1: chain links first (Wire::chain: a grouped series' link is what the chain gave the input), then
      // the other wires in id order.
      bool first = true;
      for (const bool chainPass : {true, false})
        for (const uint32_t j : *group) {
          const LWire& w = wp.wires[into[j]];
          if (w.wire->chain != chainPass) continue;
          const PortRef src = arriving(w);
          sum = sum.node == graph::kNone ? src : ir.atom("add", {sum, src}, wid(w, first ? kWTerm : kWSum));
          first = false;
        }
      if (gate) sum = ir.atom("gt", {sum, b.c0()}, wid(f, kWGate));
      if (pin.node != graph::kNone) {
        p.connect(sum, pin);
        for (const uint32_t j : *group) b.wireEnd(wp.wires[into[j]].wire->id, sum, pin.node, wp.wires[into[j]].wire->id.value);  // WI.2
      }
    }
  }
  // The sites: the modulated params first, in the order of their first wire (T4.7), then the automated ones.
  std::vector<Site> sites;
  auto siteOf = [&](uint32_t dev, std::string_view name) -> Site& {
    for (Site& s : sites)
      if (s.dev == dev && s.name == name) return s;
    Site s;
    s.dev = dev;
    s.name = std::string(name);
    const LDev& d = td[dev];
    const ParamPin pp = *realParamPin(*d.callee, name);
    s.decl = &d.callee->paramDecl(pp.node);
    if (b.calls[dev] != graph::kNone) s.pins.push_back(PortRef{b.calls[dev], pp.pin});
    if (b.pl != nullptr) s.lane = b.pl->laneOf(d.device->id, name);
    sites.push_back(std::move(s));
    return sites.back();
  };
  sites.reserve(wp.wiresInto(node).size());
  for (const uint32_t wi : wp.wiresInto(node)) {
    const LWire& w = wp.wires[wi];
    if (w.input) continue;  // TX.patching: inputs were summed above
    siteOf(w.toDev, td[w.toDev].callee->nodeName(w.paramNode)).wires.push_back(&w);
  }
  // GU.1: every real param of a lowered device that an automation lane drives (its curve atom after the knob).
  if (b.pl != nullptr && !b.pl->laned.empty())
    for (uint32_t k = 0; k < td.size(); ++k) {
      const LDev& d = td[k];
      if (d.callee == nullptr || d.remote || d.bypass || b.calls[k] == graph::kNone) continue;
      const auto it = b.pl->laned.find(d.device->id.value);
      if (it == b.pl->laned.end()) continue;
      for (const auto& [name, lane] : it->second)
        if (realParamPin(*d.callee, name)) (void)siteOf(k, name);
    }
  // FD.11 (lower.h "Lane tabs"): a value block with lane offsets is a site too (its lanes: All + offset, in knob
  // position, before its curve atom), wired or not.
  for (uint32_t k = 0; k < td.size(); ++k) {
    const LDev& d = td[k];
    if (d.callee == nullptr || b.calls[k] == graph::kNone || !realParamPin(*d.callee, kValueParam)) continue;
    if (laneTabsOf(b.lib, b.pl, d).lanes != 0) (void)siteOf(k, kValueParam);
  }
  // A site's value.
  auto compute = [&](size_t si) -> PortRef {
    if (sites[si].resolved) return sites[si].value;
    const uint32_t dev = sites[si].dev;
    const std::string name = sites[si].name;
    const graph::ParamDecl& decl = *sites[si].decl;
    const LDev& d = td[dev];
    const std::string devId = std::to_string(d.device->id.value);
    // Stages 2 and 3: value = clamp(centre + Σ signals, lo, hi), rounded to `step` (step 1: floor(x + 0.5), T4.7's
    // rounding).
    PortRef v;
    // FD.2 (lower.h "Lane cables"): a lane cable drives the control: its value is per lane (every atom below broadcasts).
    // FD.11 (lower.h "Lane tabs"): a value block with lane offsets: its knob position is per lane (All + offset) too.
    const LaneTabs tabs = name == kValueParam ? laneTabsOf(b.lib, b.pl, d) : LaneTabs{};
    const bool laned = tabs.lanes != 0 ||
                       std::any_of(sites[si].wires.begin(), sites[si].wires.end(),
                                   [&](const LWire* w) { return perChannel(*w); });
    // A Depth wire's term: depth · the normalised source (in knob position; MX.5: in units on a number curve).
    // SW-B-06: fixed defaults (the depth, scale and offset arrive as runtime params, addParams), so a moved depth or a
    // polarity toggle leaves the patch, its unit hash and its JIT key as they were. MD.1: depth · (scale · src +
    // offset) = (depth · scale) · src + depth · offset: the two products at param rate, one muladd per sample (as the
    // old Travel law's one mul).
    auto depthTerm = [&](const LWire& w) {
      const std::string id = std::to_string(w.wire->id.value);
      const PortRef amt = ir.param("w" + id, 0.0, -1.0, 1.0, wid(w, kWAmount));
      const PortRef k = ir.param("wk" + id, 0.0, -kDepthMapLimit, kDepthMapLimit, wid(w, kWDepthScale));
      const PortRef c = ir.param("wc" + id, 0.0, -kDepthMapLimit, kDepthMapLimit, wid(w, kWDepthOffset));
      const PortRef gain = ir.atom("mul", {amt, k}, wid(w, kWDepthGain));
      const PortRef bias = ir.atom("mul", {amt, c}, wid(w, kWDepthBias));
      PortRef src = arriving(w);
      static_assert(kPitchFloorHz == 1.0, "the floor is the constant 1 (c1)");
      if (w.pitch) {  // BR.AL: a pitch source in cents from middle C (wire_depth.h; stateless: pooled ids)
        const PortRef centre = ir.konst(kPitchCentreHz, kCPitchCentre);
        // BR22.C: a control outside the voices reads 0 Hz while no note plays: it holds the last pitch (a delay's time
        // fell to 0 with the voice, and cut its echoes), middle C before the first one.
        if (!d.voice) {
          const PortRef zero = b.c0();
          const PortRef held = ir.atom("latch", {src, ir.atom("gt", {src, zero}, ir.pooledId())}, wid(w, kWOwn14));
          src = ir.atom("select", {ir.atom("gt", {held, zero}, ir.pooledId()), held, centre}, ir.pooledId());
        }
        src = ir.atom("hz_to_cents", {ir.atom("max", {src, b.c1()}, ir.pooledId()), centre}, ir.pooledId());
      }
      return ir.atom("muladd", {gain, src, bias}, wid(w, kWTerm));
    };
    auto addStage = [&](const std::vector<const LWire*>& list, double lo, double hi, bool clamp, double step) {
      auto tid = [&](uint32_t k) { return wid(*list.front(), kWTarget + k); };
      const PortRef centre = v;
      PortRef sum = kPending;
      for (size_t i = 0; i < list.size(); ++i) {
        const PortRef src = list[i]->wire->depth() ? depthTerm(*list[i]) : arriving(*list[i]);  // MX.5: in units
        sum = i == 0 ? src : ir.atom("add", {sum, src}, wid(*list[i], kWSum));
      }
      PortRef x = ir.atom("add", {centre, sum}, tid(kTUAdd));
      if (clamp) x = ir.atom("clip", {x, ir.literal(lo), ir.literal(hi)}, tid(kTUClip));
      if (step == 1.0) {
        x = ir.atom("floor", {ir.atom("add", {x, ir.konst(0.5, kCHalf)}, tid(kTURoundAdd))}, tid(kTUFloor));
      } else if (step > 0.0) {
        const PortRef q = ir.atom("floor", {ir.atom("add", {ir.atom("mul", {x, ir.literal(1.0 / step)}, tid(kTURoundStep)),
                                                            ir.konst(0.5, kCHalf)},
                                                   tid(kTURoundAdd))},
                                  tid(kTUFloor));
        x = ir.atom("mul", {q, ir.literal(step)}, tid(kTURoundMul));
      }
      v = x;
    };
    // GU.1 (lower.h "Modulation wires"): a control. Stage 1 in knob position: the Depth wires (MD.1: depth · the
    // normalised source) and, on a curve that is not linear, the Raw wires (+1 = the whole travel); the `curve` atom;
    // stage 2 on a linear curve: the Raw wires in the curve's units, then its output conversion.
    const dsp::Curve curve = controlCurve(*d.device, name, decl);
    const bool inUnits = addsInUnits(curve);
    const bool depthUnits = depthInUnits(curve);  // MX.5: Depth wires add in the curve's units
    std::vector<const LWire*> wires, added;
    for (const LWire* w : sites[si].wires) (w->wire->depth() ? !depthUnits : !inUnits) ? wires.push_back(w) : added.push_back(w);
    // The site's own nodes: keyed by its first wire, else its automation lane.
    const LWire* first = !sites[si].wires.empty() ? sites[si].wires.front() : nullptr;
    auto sid = [&](uint32_t k) {
      if (first != nullptr) return wid(*first, kWTarget + k);
      if (sites[si].lane != 0) return nodeIdFor(NodeRole::Wire, sites[si].lane, kWTarget + k);
      return ir.pooledId();  // FD.11: a site only for its lane offsets (stateless nodes: the literal pool)
    };
    // the knob position (param rate); its default the declared default's position
    const double knobDefault = dsp::curvePosition(declaredCurve(decl), decl.defaultValue.value(), 0.0);
    PortRef pk = ir.param("d" + devId + "__" + name, knobDefault, 0.0, 1.0, sid(kTKnob));
    if (tabs.lanes != 0) pk = laneOffsets(b, pk, tabs, d.device->id);  // FD.11: every lane's position, All + offset
    PortRef p = pk;
    if (!wires.empty()) {
      PortRef sum;
      for (size_t i = 0; i < wires.size(); ++i) {
        const LWire& w = *wires[i];
        PortRef term;
        if (w.wire->depth()) {
          term = depthTerm(w);
        } else {
          term = arriving(w);  // a Raw wire into a curved control: its signal is the position it adds
        }
        sum = i == 0 ? term : ir.atom("add", {sum, term}, wid(w, kWSum));
      }
      p = ir.atom("add", {pk, sum}, sid(kTAdd));
    }
    // (Without LowerOptions::curveSlotOf the lowering numbers its driven controls 1, 2, … itself: graph.curveSlots.)
    const uint32_t slot = b.o.curveSlotOf  ? b.o.curveSlotOf(d.device->id, name)
                          : curves != nullptr ? static_cast<uint32_t>(curves->size() + 1)
                                              : 0u;
    const size_t siteIndex = curves != nullptr ? curves->size() : 0;
    if (curves != nullptr) {
      curves->push_back(CurveSite{b.track != nullptr ? b.track->id : TrackId{}, d.device->id, name, slot, curve});
      curves->back().held = !sites[si].wires.empty() || sites[si].lane != 0;  // FD.11: lane offsets only: not held
    }
    const bool convertLater = !added.empty() && curve.output != dsp::CurveOutput::None;
    v = ir.atom("curve", {p, ir.literal(convertLater ? 0.0 : 1.0), ir.literal(static_cast<double>(slot))}, sid(kTCurve));
    const PortRef curved = v;
    if (!added.empty()) {
      double lo = std::min(curve.min, curve.max), hi = std::max(curve.min, curve.max);
      if (curve.mode == dsp::CurveMode::Signed) {
        hi = std::max(std::fabs(lo), std::fabs(hi));
        lo = -hi;
      }
      addStage(added, lo, hi, curve.mode != dsp::CurveMode::Wrap, curve.step);
    }
    if (first != nullptr) {  // the ring: in position (the views clamp it), or in the curve's units after stage 2
      const uint32_t ring = b.o.ringSlotBase != 0 && slot != 0 ? b.o.ringSlotBase + slot : 0u;
      if (ring != 0) {
        PortRef moved = added.empty() ? ir.atom("sub", {p, pk}, sid(kTMoved)) : ir.atom("sub", {v, curved}, sid(kTMoved));
        if (laned) moved = ir.atom("channel", {moved, b.c0()}, sid(kTMovedLane));
        moved = ir.atom("voice_last", {moved}, sid(kTMovedVoice));
        ir.atom("trace_tap", {ir.own(static_cast<double>(ring), sid(kTRingSlot)), moved}, sid(kTRing), 1);
      }
      if (taps != nullptr)
        taps->push_back(ModulationTap{d.device->id, name, track, ring,
                                      added.empty() ? ModulationTap::Domain::Position : ModulationTap::Domain::Curve});
    }
    if (convertLater) v = ir.atom("db_to_gain", {v}, wid(*added.front(), kWTarget + static_cast<uint32_t>(kTUConv)));
    if (curves != nullptr) {  // TX.mod-bands: the final value (the response displays' set port)
      (*curves)[siteIndex].value = ir.idOf(v.node);
      (*curves)[siteIndex].valuePort = v.port;
    }
    sites[si].resolved = true;
    sites[si].value = v;
    return v;
  };
  for (size_t i = 0; i < sites.size(); ++i) {
    const PortRef v = compute(i);
    for (const PortRef& pin : sites[i].pins) {
      ir.patch().connect(v, pin);
      for (const LWire* w : sites[i].wires) b.wireEnd(w->wire->id, v, pin.node, sites[i].wires.front()->wire->id.value);  // WI.2
    }
  }
  // GU.f4 (lower.h "Structural value blocks"): an undriven stepped (or constant) value block choosing a branch is its value's literal
  // (the float the runtime param would hold), so the optimiser folds the choice.
  if (b.pl != nullptr && !b.pl->literal.empty()) {
    std::vector<std::pair<double, PortRef>> made;  // one literal node per value
    for (uint32_t k = 0; k < td.size(); ++k) {
      const LDev& d = td[k];
      if (d.callee == nullptr || d.remote || d.bypass || b.calls[k] == graph::kNone || !b.pl->isLiteral(d.device->id)) continue;
      const auto pp = realParamPin(*d.callee, kValueParam);
      if (!pp) continue;
      const double v = static_cast<float>(paramValue(*d.device, kValueParam, d.callee->paramDecl(pp->node)));
      auto it = std::find_if(made.begin(), made.end(), [&](const auto& m) { return std::bit_cast<uint64_t>(m.first) == std::bit_cast<uint64_t>(v); });
      if (it == made.end()) it = made.insert(made.end(), {v, ir.literal(v)});
      ir.patch().connect(it->second, PortRef{b.calls[k], pp->pin});
    }
  }
  // FD.3 (lower.h "Ranged value blocks"): an undriven ranged value block's param is a root param of the same name the
  // flattener would give it (d<id>__value: lowerParams writes it as before), declared with its curve's range.
  for (uint32_t k = 0; k < td.size(); ++k) {
    const LDev& d = td[k];
    if (d.callee == nullptr || d.remote || d.bypass || b.calls[k] == graph::kNone || !rangedValueBlock(*d.device)) continue;
    if (b.pl != nullptr && b.pl->isLiteral(d.device->id)) continue;
    if (std::any_of(sites.begin(), sites.end(), [&](const Site& s) { return s.dev == k && s.name == kValueParam; })) continue;  // driven
    const auto pp = realParamPin(*d.callee, kValueParam);
    if (!pp) continue;
    // SW-B-06: its default is the range's low end, not the knob's value (that arrives as the runtime param: a knob move
    // leaves the patch as it was). The range is the curve's: an edit of it is structural (apply.cpp SetParamCurve).
    const dsp::Curve* c = d.device->curve(kValueParam);
    PortRef root = ir.param("d" + std::to_string(d.device->id.value) + "__" + std::string(kValueParam), c->min, c->min, c->max,
                            nodeIdFor(NodeRole::Device, d.device->id.value, kDRanged));
    ir.patch().connect(root, PortRef{b.calls[k], pp->pin});
  }
}


// IG.1-2: the polyphony and voice stealing of the voice contexts a track's patch holds (model.h "Instrument groups"):
// the largest voice count (an instrument group's `voices` setting — 1 when mono —; 0: the link's default) and the first
// group's stealing.
void contextPolyphony(const TrackDevs& devs, const Callees* lib, uint32_t& polyphony, int32_t& steal) {
  (void)lib;
  polyphony = 0;
  steal = -1;
  for (const uint32_t k : devs.contexts) {
    const LDev& c = devs[k];
    if (!isContextGroup(c)) continue;
    const GroupPolyphony gp = groupPolyphony(*c.device);
    polyphony = std::max(polyphony, gp.mono ? 1u : gp.voices);
    if (steal < 0 && c.device->setting(kGroupSteal) != nullptr) steal = static_cast<int32_t>(gp.steal);
  }
}

// GU.7 (panel.h "Displays tapped by the lowering"): the taps of the displays placed on this patch's groups' panels, on
// the outputs they show. Node ids: the tapped device's TuningNode / SendInput spaces (a device id is never a tuning or
// track id): a signal tap of output p < 2 takes TuningNode k = 6p … 6p + 5, a voice tap of output p < 16 SendInput k = p. A
// block that plays or reads the notes (playGroup, newestNote) and a value block with a lane spread use some of these
// places themselves: a tap's node whose place is taken gets the same place in NodeRole::Tap. Without metaSlotOf (tools, tests) or a slot: none.
void panelTapsOf(Build& b) {
  if (b.resources == nullptr || !b.o.metaSlotOf) return;
  std::vector<PanelTap> want;
  for (size_t k = 0; k < b.td.size(); ++k) {
    const Device& g = *b.td[k].device;
    if (!isGroupDevice(g) || !g.hasPanel() || b.td[k].remote) continue;
    for (PanelTap& t : panelTaps(*g.panel)) want.push_back(std::move(t));
  }
  if (want.empty()) return;
  std::sort(want.begin(), want.end(), [](const PanelTap& x, const PanelTap& y) {
    return std::tie(x.device, x.kind, x.port, x.traces) < std::tie(y.device, y.kind, y.port, y.traces);
  });
  want.erase(std::unique(want.begin(), want.end()), want.end());
  std::unordered_map<uint32_t, uint32_t> at;
  for (uint32_t k = 0; k < b.td.size(); ++k) at.emplace(b.td[k].device->id.value, k);
  // An output of a device here that a signal tap may take (the first two), or kNone.
  auto tappable = [&](DeviceId dev, const std::string& name, uint32_t& k, uint32_t& port) {
    const auto it = at.find(dev.value);
    if (it == at.end()) return PortRef{graph::kNone, 0};
    k = it->second;
    const LDev& d = b.td[k];
    if (d.remote || d.callee == nullptr || b.calls[k] == graph::kNone) return PortRef{graph::kNone, 0};
    port = signalOutput(*d.callee, name);
    if (port == graph::kNone || port >= 2) return PortRef{graph::kNone, 0};
    return outOf(b, k, static_cast<uint16_t>(port));
  };
  // The id of a tap's node on device `id`, place k (0–15 TuningNode, 16–31 SendInput): the older one, unless a node of the
  // device itself stands there.
  std::vector<uint32_t> tapped;
  for (const PanelTap& t : want) {
    tapped.push_back(t.device.value);
    for (const auto& tr : t.traces) tapped.push_back(tr.first.value);
  }
  std::sort(tapped.begin(), tapped.end());
  const std::vector<uint32_t> taken = b.ir.takenBy(tapped);
  auto tapId = [&](NodeRole role, uint32_t id, uint32_t k) {
    const uint32_t own = nodeIdFor(role, id, k);
    if (!std::binary_search(taken.begin(), taken.end(), own)) return own;
    const uint32_t apart = nodeIdFor(NodeRole::Tap, id, role == NodeRole::SendInput ? kEntityNodeSlots + k : k);
    return apart != 0 ? apart : b.ir.pooledId();  // (a device id past its range)
  };
  // Channel 0 of a tapped output: one node per (device, output), shared by its single tap and every trace tap of it.
  std::unordered_map<uint64_t, PortRef> left;
  auto channel0 = [&](uint32_t id, uint32_t port, const PortRef& x) {
    const uint64_t key = (static_cast<uint64_t>(id) << 1) | port;
    if (const auto it = left.find(key); it != left.end()) return it->second;
    const PortRef l = b.ir.atom("channel", {x, b.c0()}, tapId(NodeRole::TuningNode, id, 6 * port));
    left.emplace(key, l);
    return l;
  };
  std::unordered_set<uint64_t> traced;  // the first signals of the trace taps made (one per first signal)
  std::unordered_set<uint64_t> voiced;  // BR21.D: the outputs given a voice tap (device << 32 | port)
  auto record = [&](const PanelTap& t, const std::string& path, uint32_t slot, uint32_t channels = 0) {
    LoweredProject::MetaResource m;
    m.track = b.track != nullptr ? b.track->id : TrackId{};
    m.device = t.device;
    m.path = path;
    m.request = meta::ResourceRequest{t.kind == ElementTap::Voice ? meta::ResourceKind::VoiceTap : meta::ResourceKind::SignalTap, 0};
    m.request.channels = static_cast<uint8_t>(channels);  // MX.7a: a trace_tap's ring (0: the 4-channel one)
    m.slot = slot;
    b.resources->push_back(std::move(m));
  };
  for (const PanelTap& t : want) {
    if (!t.traces.empty()) {  // MX.2 / MX.7a (panel.h "Trace taps"): beat and channel 0 of every signal on one ring
      uint32_t k0 = 0, p0 = 0;
      const PortRef x0 = tappable(t.device, t.port, k0, p0);
      if (x0.node == graph::kNone) continue;
      const uint32_t id = t.device.value;
      const uint64_t first = (static_cast<uint64_t>(id) << 1) | p0;
      if (traced.count(first) != 0) continue;
      if (t.traces.size() + 1 > kMaxTraceSignals) continue;
      std::vector<PortRef> ch{channel0(id, p0, x0)};
      bool ok = true;
      for (size_t i = 0; i < t.traces.size() && ok; ++i) {
        uint32_t ki = 0, pi = 0;
        const PortRef xi = tappable(t.traces[i].first, t.traces[i].second, ki, pi);
        ok = xi.node != graph::kNone;
        if (ok) ch.push_back(channel0(t.traces[i].first.value, pi, xi));
      }
      if (!ok) continue;
      const std::string path = traceTapPath(t);
      const uint32_t slot = b.o.metaSlotOf(t.device, path, 0);
      if (slot == 0) continue;
      traced.insert(first);
      // Its own nodes: TuningNode k 12 + 2·p0 (the beat) and 13 + 2·p0 (the tap) of the first signal's device (a single
      // tap of output p takes 6p … 6p + 5 < 12).
      const PortRef beat = b.ir.atom("transport.beat", {}, tapId(NodeRole::TuningNode, id, 12 + 2 * p0));
      const PortRef sl = b.ir.literal(static_cast<double>(slot));
      if (ch.size() <= 3) {  // the 4-channel ring: signal_tap(beat, s0[0], s1[0], s2[0]) (s1 again when there are two)
        b.ir.atom("signal_tap", {beat, ch[0], ch[1], ch.size() == 2 ? ch[1] : ch[2], sl},
                  tapId(NodeRole::TuningNode, id, 13 + 2 * p0));
        record(t, path, slot);
      } else {  // MX.7a: trace_tap(slot, beat, s0[0], …): a ring of 1 + n channels
        std::vector<PortRef> ins{sl, beat};
        ins.insert(ins.end(), ch.begin(), ch.end());
        b.ir.atom("trace_tap", std::span<const PortRef>(ins), tapId(NodeRole::TuningNode, id, 13 + 2 * p0),
                  static_cast<uint16_t>(ins.size() - 1));
        record(t, path, slot, static_cast<uint32_t>(ins.size() - 1));
      }
      continue;
    }
    const auto it = at.find(t.device.value);
    if (it == at.end()) continue;
    const uint32_t k = it->second;
    const LDev& d = b.td[k];
    if (d.remote || d.callee == nullptr || b.calls[k] == graph::kNone) continue;
    if (t.perVoice && !d.voice) continue;  // BR21.D: a plot's per-voice taps only where its signals run per voice
    const uint32_t port = signalOutput(*d.callee, t.port);
    if (port == graph::kNone || (t.kind == ElementTap::Signal ? port >= 2 : port >= kEntityNodeSlots)) continue;
    // (one voice tap per output: an orbit and a plot of the same output share it)
    if (t.kind == ElementTap::Voice && !voiced.insert((static_cast<uint64_t>(t.device.value) << 32) | port).second) continue;
    const PortRef x = outOf(b, k, static_cast<uint16_t>(port));
    if (x.node == graph::kNone) continue;
    const std::string path = tapPath(t.kind, t.port);
    const uint32_t slot = b.o.metaSlotOf(t.device, path, 0);
    if (slot == 0) continue;
    const uint32_t id = t.device.value;
    const PortRef sl = b.ir.literal(static_cast<double>(slot));
    if (t.kind == ElementTap::Voice) {
      b.ir.atom("voice_tap", {x, sl}, tapId(NodeRole::SendInput, id, port));
    } else {
      auto nid = [&](uint32_t j) { return tapId(NodeRole::TuningNode, id, 6 * port + j); };
      const PortRef l = channel0(id, port, x), r = b.ir.atom("channel", {x, b.c1()}, nid(1));
      const PortRef beat = b.ir.atom("transport.beat", {}, nid(2));
      // The note-locked timebase: the lowest sounding voice's pitch where the signal runs per voice.
      const PortRef note = d.voice ? b.ir.atom("voice_lowest", {b.ir.atom("voice.hz", {}, nid(3))}, nid(4)) : b.c0();
      b.ir.atom("signal_tap", {beat, note, l, r, sl}, nid(5));
    }
    record(t, path, slot);
  }
}

// ---- Oversampled groups (TX.group-oversample; lower.h "Oversampled groups") ------------------------------------------
// Per device inside an oversampled group (at any depth) and per oversampled group itself: the OUTERMOST oversampled
// group holding it (its region) and that region's factor, the largest of the nest (regions do not nest: an inner
// group asking for less is already covered, one asking for more raises the whole region).
struct OsRegion {
  uint32_t group = 0;   // the outermost oversampled group (device id)
  uint32_t factor = 1;  // the region's factor
};
using OsRegions = std::unordered_map<uint32_t, OsRegion>;
OsRegions oversampledGroups(const Project& p) {
  OsRegions out;
  forEachTrack(p, [&](const Track& t, const Track*) {
    std::unordered_map<uint32_t, const Device*> byId;
    for (const DevicePtr& d : t.devices) byId.emplace(d->id.value, d.get());
    auto factorOf = [](const Device& g) { return g.active ? groupOversampleFactor(g) : 1u; };
    std::unordered_map<uint32_t, uint32_t> outer;  // device → its outermost oversampled group (self included)
    for (const DevicePtr& d : t.devices) {
      uint32_t o = 0;
      const Device* cur = d.get();
      for (uint32_t step = 0; cur != nullptr && step <= kMaxGroupDepth; ++step) {
        if (factorOf(*cur) > 1) o = cur->id.value;
        if (!cur->group.valid()) break;
        const auto it = byId.find(cur->group.value);
        cur = it != byId.end() ? it->second : nullptr;
      }
      if (o != 0) outer.emplace(d->id.value, o);
    }
    std::unordered_map<uint32_t, uint32_t> factor;  // outermost group → the largest factor of its nest
    for (const auto& [d, o] : outer) {
      uint32_t& f = factor[o];
      f = std::max(f, factorOf(*byId.at(d)));
    }
    for (const auto& [d, o] : outer) out[d] = OsRegion{o, factor[o]};
  });
  return out;
}

// Whether a callee computes anything in an oversample region of its own (at any depth of its calls): it cannot be
// called inside another region (PATCH_LANGUAGE §2.3), so a device playing it stays outside its group's region and runs
// at its own rate (the Wavetable's live path, its Shape mode). BR22.M: likewise one that plays data made for the engine
// rate (graph::engineRateAtom: a Sampler, a Convolution, a Stereo Imager's curve, the Noise module).
bool calleeOutsideRegions(const graph::Patch& callee, const graph::PatchLibrary* lib, uint32_t depth = 0) {
  for (const graph::OversampleRegion& r : callee.regions())
    if (r.factor > 1 || !r.factorFrom.empty()) return true;
  for (NodeIndex n = 0; n < callee.nodeCount(); ++n)
    if (callee.node(n).kind == graph::NodeKind::Atom && graph::engineRateAtom(callee.node(n).atom)) return true;
  if (lib == nullptr || depth > 32) return false;
  for (NodeIndex n = 0; n < callee.nodeCount(); ++n) {
    if (callee.node(n).kind != graph::NodeKind::Subcircuit) continue;
    const graph::Patch* c = lib->find(callee.subcircuit(n).patch);
    if (c != nullptr && c != &callee && calleeOutsideRegions(*c, lib, depth + 1)) return true;
  }
  return false;
}

// Puts the nodes of the devices inside oversampled groups into their regions (one OversampleRegion per outermost
// oversampled group lowered in this patch): a device's own nodes (NodeRole::Device, k 0 … 5: its call and its input
// adapters; a nested group's call too, but not the outermost group's: its terminals are the region's edge, so its In
// and Out — what the response displays probe — are base-rate values), the nodes of a wire whose
// both ends are in one region, and the nodes of a modulated param of a device inside (k ≥ 16: they take the target's
// region, so a loop through a delayed wire between members stays inside). Everything else — a group's voice sum,
// release ramp and ends (other roles), taps, sends, mixer stages — runs at the base rate; infer() puts the converters
// on every audio-rate wire across (params and constants pass as they are).
void assignOversampleRegions(graph::Patch& p, const TrackDevs& devs, const WirePlan& wp, const OsRegions& os,
                             const Callees* lib) {
  if (os.empty()) return;
  // Device id → its outermost oversampled group (absent: outside every region — the outermost group itself, whose
  // terminals are the region's edge, or a callee with a region of its own).
  std::unordered_map<uint32_t, uint32_t> devRegion;
  std::unordered_map<uint32_t, std::string> notePhase;  // outermost instrument group → its In terminal's note phase
  for (const LDev& d : devs.devs) {
    const auto it = os.find(d.device->id.value);
    if (it == os.end() || d.remote || d.callee == nullptr) continue;
    if (it->second.group == d.device->id.value) {
      // The In terminal at the note source gives the note's phase (groupNotesPatch: `phase` = phasor(voice.hz)),
      // computed outside: it enters by phase interpolation, never through the half-bands.
      if (d.callee == &groupNotesPatch()) notePhase.emplace(d.device->id.value, "d" + std::to_string(d.device->id.value) + ".phase");
      continue;
    }
    if (calleeOutsideRegions(*d.callee, lib != nullptr ? lib->lib : nullptr)) continue;
    devRegion.emplace(d.device->id.value, it->second.group);
  }
  if (devRegion.empty()) return;
  auto regionOf = [&](DeviceId d) -> uint32_t {
    const auto it = devRegion.find(d.value);
    return it != devRegion.end() ? it->second : 0u;
  };
  // Wire id → (region of from, region of to). A notes cable into a phase input computes the note's phase on the wire
  // (phasor of its Hz): into a region it is computed inside (a phase must not cross through the half-bands).
  std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> wireEnds;
  for (const LWire& w : wp.wires) {
    if (w.wire == nullptr) continue;
    const uint32_t to = w.toMixer ? 0u : regionOf(w.wire->to);
    wireEnds.emplace(w.wire->id.value, std::pair{w.phase ? to : regionOf(w.wire->from), to});
  }
  std::unordered_map<uint32_t, uint16_t> regionId;  // outermost group → region id of this patch
  auto region = [&](uint32_t group) -> uint16_t {
    if (const auto it = regionId.find(group); it != regionId.end()) return it->second;
    graph::OversampleRegion r;
    r.factor = os.at(group).factor;
    if (const auto ph = notePhase.find(group); ph != notePhase.end()) r.phase.push_back(ph->second);
    const uint16_t id = p.addRegion(std::move(r));
    regionId.emplace(group, id);
    return id;
  };
  for (NodeIndex n = 0; n < p.nodeCount(); ++n) {
    const graph::NodeKind kind = p.node(n).kind;
    if (kind != graph::NodeKind::Atom && kind != graph::NodeKind::Const && kind != graph::NodeKind::Subcircuit) continue;
    const uint32_t id = p.node(n).id.value;
    if (id < kEntityNodeBase || id >= kMorePoolBase) continue;
    const uint32_t rel = id - kEntityNodeBase, q = rel / kEntityNodeSlots, k = rel % kEntityNodeSlots;
    const uint32_t entity = q / 3, role = q % 3;
    uint32_t g = 0;
    if (const auto it = wireEnds.find(entity); it != wireEnds.end()) {
      const uint32_t slot = role * kEntityNodeSlots + k;  // NodeRole::Wire spans the three role spaces
      if (slot >= kEntityNodeSlots) g = it->second.second;                     // the modulated param's nodes
      else if (it->second.first == it->second.second) g = it->second.first;  // the wire's own nodes
    } else if (role == static_cast<uint32_t>(NodeRole::Device) && (k <= 5 || (k >= kDMixDry && k <= kDMixOut))) {
      // (BR21.B: a nested group's Mix crossfade runs with the group, inside; the outermost's is outside, at its edge)
      g = regionOf(DeviceId{entity});
    }
    if (g != 0) p.setNodeRegion(n, region(g));
  }
}

// FZ.1 (lower.h "Frozen tracks"): how a track's mixer input is made beyond the live case.
struct TrackMix {
  uint32_t frozenSlot = graph::kNone;  // valid: x = clipPlayer(frozenSlot) + the cables from other tracks
  bool sourceOff = false;              // a frozen audio track's own clips / input are not lowered
  bool frozenMono = false;             // FZ.2: the render has one channel (the own sum was mono)
  bool captureOwn = false;             // `export own` = the own contribution, summed first
};

}  // namespace

bool depthInUnits(const Project& p, const Wire& w) {
  if (!w.depth() || w.toMixer()) return false;
  const Device* d = findDevice(p, w.to).device;
  const dsp::Curve* c = d != nullptr ? d->curve(w.param) : nullptr;
  return c != nullptr && depthInUnits(*c);
}

namespace {

Result<graph::Patch> buildPatch(const Plan& pl, uint32_t index, const LowerOptions& o, const TrackDevs& devs,
                                const WirePlan& wp, bool& voices, uint32_t& polyphony, int32_t& steal, uint32_t track,
                                std::vector<ModulationTap>* taps, uint32_t clipSlot,
                                std::vector<LoweredProject::MetaResource>* resources, const Callees* lib,
                                std::vector<CurveSite>* curves, const OsRegions* os, std::vector<WireEnd>* wireEnds,
                                const TrackMix& mix, std::vector<graph::AlignSet>* align = nullptr) {
  const Node& n = pl.nodes[index];
  Ir ir(patchName(n));
  Build b{ir, o, devs, std::vector<NodeIndex>(devs.size(), graph::kNone), {}};
  b.wireEnds = wireEnds;  // WI.2
  b.graphTrack = track;
  if (const Flow* f = lib != nullptr && lib->cables != nullptr ? lib->cables->flowOf(*n.track) : nullptr) b.path = &f->path;
  b.lib = lib;
  b.wp = &wp;
  b.pl = &pl;  // GU.1
  b.node = index;
  b.track = n.track;  // T4.18
  b.resources = resources;  // TX.spectrum
  b.ctxOut.assign(devs.size(), kPending);  // IG.1-2
  b.outGlobalPin.assign(devs.size(), kPending);
  b.multi = devs.contexts.size() > 1;
  PortRef x;
  voices = n.kind == Kind::Midi && devs.voices;
  contextPolyphony(devs, lib, polyphony, steal);
  if (!voices) {
    polyphony = 0;
    steal = -1;
  }
  // The tuning nodes (when the track follows tunings): before every voice consumer.
  auto tuningNodes = [&] {
    if (!n.tunings.empty()) {
      // The tuning nodes (T2.6-fix1; one per tuning signal, chained, each taking the voices that select it: T2.6-fix3):
      // param defaults are fixed (the values arrive as params), so the IR only depends on the tunings' kinds, ids
      // and table indices. Ranges are the document's (paramRange; T2.6-fix4: the program clamps a param to its
      // declared range, so a narrower one would make the node and the static pitch differ).
      PortRef hz = ir.atom("voice.hz", {}, kVHz), cents = ir.atom("voice.cents", {}, kVCents);
      const PortRef degree = ir.atom("voice.degree", {}, kVDegree), equave = ir.atom("voice.equave", {}, kVEquave);
      const PortRef select = ir.atom("voice.tuning", {}, kVTuning);
      const PortRef c0 = ir.konst(0.0, kC0);
      for (size_t k = 0; k < n.tunings.size(); ++k) {
        const TuningNode& t = n.tunings[k];
        const std::string i = std::to_string(k + 1);
        const bool edo = t.def->edo() != nullptr;
        auto id = [&](uint32_t sub) { return nodeIdFor(NodeRole::TuningNode, t.id.value, sub); };
        auto param = [&](const char* name, double def, ParamKind kind, uint32_t sub) {
          const ParamRange r = paramRange(kind);
          return ir.param(std::string(name) + i, def, r.min, r.max, id(sub));
        };
        const PortRef tref = param("tref", 261.626, ParamKind::TuningReference, kTRef);
        const PortRef tper = param("tper", 1200.0, edo ? ParamKind::TuningEquave : ParamKind::MosPeriod, kTPer);
        const PortRef tgen = edo ? c0 : param("tgen", 700.0, ParamKind::MosGenerator, kTGen);
        const PortRef tst = edo ? c0 : param("tst", 0.0, ParamKind::MosStretch, kTSt);
        const PortRef node =
            ir.atom("tuning_hz",
                    {degree, equave, hz, cents, tgen, tper, tst, tref, ir.konst(static_cast<double>(t.table), id(kTTable)),
                     select, ir.konst(static_cast<double>(k + 1), id(kTIndex))},
                    id(kTNode));
        hz = PortRef{node.node, 0};
        cents = PortRef{node.node, 1};
      }
      ir.atom("tune_voices", {hz, cents}, kTuneVoices);
      b.tunedHz = hz;  // TMM.10-fix2: what a note source's "hz" output reads (the root's own voice.hz is the engine's)
    }
  };
  uint16_t width = graph::kWidthStereo;
  if (n.kind == Kind::Audio) {
    // T5.3: the clip player of slot `clipSlot` (stereo; the player duplicates a mono source), then the chain. Without a
    // slot nothing plays (its effects still run).
    if (clipSlot != graph::kNone) {
      x = ir.atom("clipPlayer", {ir.konst(static_cast<double>(clipSlot), kClipSlot)}, kClipPlayer);
    } else {
      x = ir.konst(0.0, kC0);
      width = graph::kWidthMono;
    }
    // T6.1: with an input, the monitor gate crossfades the clips and the input (runtime param "<id>:monitor", smoothed
    // like every mixer gain: switching is click-free, a settled gate costs a multiply-add per sample and channel).
    // RT.2 (lower.h "Audio In"): the input is the Audio In's signal — Ext. In: `trackInput` of the track's input slot (its
    // clip slot: one per track, so the tracks of one unit each have their own); a cable: `in m<wire>`, the source's
    // export (a mixer out: its `post`; Resampling: the master without this track), also exported as `rec` (the
    // recorder's capture point: what the take records, before the gate).
    const Wire* cable = pl.audioInOf(*n.track);
    const bool hears = pl.hearsAudioIn(*n.track);
    if ((hears || cable != nullptr) && !mix.sourceOff) {
      const PortRef mon = hears ? ir.param("monitor", 0.0, 0.0, 1.0, kMonitor) : PortRef{};
      const PortRef time = hears ? ir.konst(static_cast<double>(o.smoothingMs) * 1e-3, kCTime) : PortRef{};
      PortRef in;
      if (cable != nullptr) {
        constexpr graph::PortType kRoute = graph::portType(graph::Kind::Infer, graph::Rate::Audio, graph::Poly::Global, graph::kWidthInfer);
        in = ir.input("m" + std::to_string(cable->id.value), ir.konst(0.0, kC0),
                      nodeIdFor(NodeRole::Wire, cable->id.value, kWIn), kRoute);
        ir.exportPort("rec", in, kAudioInRec);
      } else {
        const double slot = clipSlot != graph::kNone ? static_cast<double>(clipSlot) : 0.0;
        in = ir.atom("trackInput", {ir.konst(slot, kTrackInSlot)}, kTrackIn);
      }
      if (!hears) {
        // (the clips alone)
      } else if (clipSlot != graph::kNone) {
        const PortRef clips = ir.atom("gain", {x, ir.atom("sub", {ir.konst(1.0, kC1), mon}, kMonNot), time}, kMonClips);
        x = ir.atom("gain_add", {clips, in, mon, time}, kMonSum);
      } else {
        x = ir.atom("gain", {in, mon, time}, kMonSum);
        width = graph::kWidthStereo;
      }
    }
  } else if (n.kind == Kind::Midi) {
    // IG.1-2 (lower.h "Voice contexts"): the path starts at the notes — a voice context at its head plays them (its
    // output from there on), a meta module there reads the newest note; anything else hears silence.
    if (voices) tuningNodes();
    x = ir.konst(0.0, kC0);
    width = graph::kWidthMono;
  } else if (n.kind == Kind::Return) {
    // The sum of the sends into it (T3.17-fix2): one input and one gain_add per sender, ids from the sender.
    const PortRef c0 = ir.konst(0.0, kC0);
    const PortRef time = ir.konst(static_cast<double>(o.smoothingMs) * 1e-3, kCTime);
    const PortRef floor = ir.konst(kMinVolumeDb, kCFloor);
    PortRef acc = c0;
    for (const SendLink& l : pl.sends) {
      if (l.to != index) continue;
      const uint32_t from = pl.nodes[l.from].track->id.value;
      auto id = [&](uint32_t sub) { return nodeIdFor(NodeRole::SendInput, from, sub); };
      PortRef src = ir.input("s" + std::to_string(from), c0, id(kSIn));
      if (l.delayed) src = ir.atom("z1", {src}, id(kSDelay));  // closes a loop: 1 sample (SPEC §15 2026-10-24)
      const PortRef level = ir.param("send" + std::to_string(from), kMinVolumeDb, kMinVolumeDb, kMaxVolumeDb, id(kSLevel));
      const PortRef g = ir.atom("select", {ir.atom("le", {level, floor}, id(kSLe)), c0, ir.atom("db_to_gain", {level}, id(kSDb))},
                                id(kSGain));
      acc = ir.atom("gain_add", {acc, src, g, time}, id(kSAdd));
    }
    // BR17.K (model.h "Bus nodes"): the Send nodes' cables into this bus, at 0 dB, in the same sum (a loop's through z1).
    // FZ.6: each behind its track's solo gate (addParams), smoothed as a send's level; a mute leaves it open.
    for (const uint32_t wi : wp.wiresInto(index)) {
      const LWire& w = wp.wires[wi];
      if (!w.toBus) continue;
      auto wid = [&](uint32_t k) { return nodeIdFor(NodeRole::Wire, w.wire->id.value, k); };
      constexpr graph::PortType kRoute = graph::portType(graph::Kind::Infer, graph::Rate::Audio, graph::Poly::Global, graph::kWidthInfer);
      PortRef src = ir.input("m" + std::to_string(w.wire->id.value), c0, wid(kWIn), kRoute);
      if (w.delayed) src = ir.atom("z1", {src}, wid(kWDelay));
      const PortRef gate = ir.param(busGateName(*w.wire), 1.0, 0.0, 1.0, wid(kWAmount));
      acc = ir.atom("gain_add", {acc, src, gate, time}, wid(kWSum));
    }
    x = acc;
  } else {
    x = ir.input("in", ir.konst(0.0, kC0), kIn);
  }
  if (n.kind != Kind::Midi) b.sourceX = x;  // TX.all-free
  x = chainOf(b, devs.top, 0, x, width);
  // TX.patching: the free devices (out of the series): called, the audio input the chain would feed (the first
  // non-const `in`) reading zero until a wire reaches it, the other inputs their defaults; their outputs feed only
  // wires (unread, the compiler drops them).
  for (const uint32_t k : devs.offPath) {
    if (isContextGroup(devs[k])) {  // IG.1-2: an instrument group off the path (read by its wires)
      uint16_t w = graph::kWidthStereo;
      (void)playGroup(b, k, w);
      continue;
    }
    const NodeIndex c = callDevice(ir, devs[k], b.wp);
    b.calls[k] = c;
    // (A free meta device plays its Nested form: every input has its default already.)
    const bool own = isMetaDevice(*devs[k].device) && !devs[k].bypass;
    // WI.2: a bool input (a logic block's: `and`, a flip-flop's) is no audio input: the zero (a real) would be refused
    // there, so a free logic block — or one a cut link took off the path — keeps its input's own default.
    if (const uint32_t in = own ? graph::kNone : audioInIndex(*devs[k].callee);
        in != graph::kNone && devs[k].callee->outputType(inputNode(*devs[k].callee, in), 0).kind != graph::Kind::Bool) {
      if (b.freeZero.node == graph::kNone) b.freeZero = ir.konst(-0.0, kCFreeZero);
      ir.patch().connect(b.freeZero, PortRef{c, static_cast<uint16_t>(in)});
    }
    maskDevice(b, k);  // FD.5
    mixDevice(b, k);   // BR21.B
  }
  finishGroups(b);  // IG.1-2: the instrument groups' ends, their members called
  // IG.1-2: the contexts lowered here for another track's path send it their output (`export v<device>`).
  for (const WirePlan::Remote& r : wp.remotes) {
    if (r.host != index) continue;
    const LDev& d = devs[r.hostDev];
    PortRef y = b.ctxOut[r.hostDev];
    if (y.node == graph::kNone && b.calls[r.hostDev] != graph::kNone)
      y = ir.atom("voice_sum", {PortRef{b.calls[r.hostDev], 0}}, nodeIdFor(NodeRole::Device, d.device->id.value, kDVoiceSum));
    if (y.node == graph::kNone) y = b.c0();
    ir.exportPort(remotePortName(d.device->id), y, nodeIdFor(NodeRole::Device, d.device->id.value, 15));
  }
  finishDones(b);  // several voice contexts: the AND of their ends
  // TX.all-free (lower.h "The main path"): the mixer hears the main path's end when the path reaches it, plus every other
  // wire into it (in id order: a block's output with all its channels, a voice signal through the wire's reducer, the
  // track's own signal; through a z1 when it closes a loop). Nothing: silence.
  {
    PortRef y = devs.complete ? x : kPending;
    // BR25.A (lower.h "Lane cables" MERGE): the path ends in a lane cable: the mixer takes one stereo signal.
    if (y.node != graph::kNone && mix.frozenSlot == graph::kNone && b.path != nullptr && b.path->complete && !b.path->links.empty())
      if (const WireId last = b.path->links.back(); b.mergeOf(last) != 0) y = mergeCable(b, y, last, b.mergeOf(last));
    // FZ.1: a frozen track's own contribution is its render (its own mixer cables were left out with its blocks).
    if (mix.frozenSlot != graph::kNone)
      y = ir.atom("clipPlayer", {ir.konst(static_cast<double>(mix.frozenSlot), kFrozenSlot)}, kFrozenPlayer);
    if (mix.frozenSlot != graph::kNone && mix.frozenMono) y = ir.atom("channel", {y, b.c0()}, kFrozenMono);
    // VS.15 (lower.h "Aligned cables"): the track's own ways into its mixer (parallel chains at its end) arrive aligned.
    graph::AlignSet ways;
    uint32_t numWays = y.node != graph::kNone && mix.frozenSlot == graph::kNone ? 1u : 0u;
    for (const uint32_t wi : wp.wiresInto(index))
      if (const LWire& w = wp.wires[wi]; w.toMixer && !w.toBus && !w.delayed && w.fromNode == index) ++numWays;
    auto alignedWay = [&](PortRef src, uint32_t id) {
      if (numWays < 2) return src;
      const PortRef frames = ir.konst(0.0, ir.pooledId());
      ways.cables.push_back(graph::AlignCable{ir.idOf(src.node), src.port, ir.idOf(frames.node)});
      return ir.atom("latency", {src, frames}, id);
    };
    if (y.node != graph::kNone && mix.frozenSlot == graph::kNone) y = alignedWay(y, kPathAlign);
    // own: 1 the track's own cables only, 2 the other tracks' only, 0 every cable (in id order: the playback IR).
    auto sumWires = [&](int own) {
      for (const uint32_t wi : wp.wiresInto(index)) {
        const LWire& w = wp.wires[wi];
        if (!w.toMixer || w.toBus || (own == 1 && w.fromNode != index) || (own == 2 && w.fromNode == index)) continue;
        auto wid = [&](uint32_t k) { return nodeIdFor(NodeRole::Wire, w.wire->id.value, k); };
        PortRef src;
        if (w.fromNode != index) {  // TX.all-free-fix1: from another track (a send-like route): every channel, summed voices
          constexpr graph::PortType kRoute = graph::portType(graph::Kind::Infer, graph::Rate::Audio, graph::Poly::Global, graph::kWidthInfer);
          src = ir.input("m" + std::to_string(w.wire->id.value), b.c0(), wid(kWIn), kRoute);
        } else {
          src = w.fromTrack ? b.sourceX : outOf(b, w.fromDev, w.fromPort);
          if (src.node == graph::kNone) continue;
          if (const uint16_t lanes = b.mergeOf(w); lanes != 0) src = mergeCable(b, src, w.wire->id, lanes);  // BR25.A (another track's: in its patch)
          if (w.reduce) src = ir.atom(reducerAtom(w.reducer), {src}, wid(kWReduce));
        }
        if (w.delayed) src = ir.atom("z1", {src}, wid(kWDelay));
        else if (w.fromNode == index) src = alignedWay(src, wid(kWOwn14));
        y = y.node == graph::kNone ? src : ir.atom("add", {y, src}, wid(kWSum));
      }
    };
    if (mix.captureOwn) {  // FZ.1: the freeze render's capture point
      sumWires(1);
      ir.exportPort("own", y.node == graph::kNone ? b.c0() : y, kOwnExport);
      sumWires(2);
    } else {
      sumWires(0);
    }
    if (ways.cables.size() > 1) b.align.push_back(std::move(ways));
    if (y.node == graph::kNone) y = ir.konst(0.0, kC0);
    x = y;
  }
  gainStages(ir, n.kind, n.track->mixer.panMode, x, o.smoothingMs);
  panelTapsOf(b);  // GU.7
  lowerSites(b, index, track, wp, taps, curves);  // T4.7; GU.1
  finishMixes(b);  // BR21.B: the group crossfades' dry (what reaches each group's input) and Mix
  finishMixAnalysers(b);  // BR22.F: the analysers at a crossfaded group's end show its output
  finishLaneAnalysers(b);  // BR25.A3: those that hear lanes show them merged
  finishMasks(b);  // FD.5: the masked modules' passing lanes
  if (ir.literalOverflow())
    return Error{ErrorCode::Overflow, "lower: track " + std::to_string(n.track->id.value) + ": more than a million constants", {}};
  if (const std::string wrong = ir.finish(); !wrong.empty())
    return Error{ErrorCode::Overflow, "lower: track " + std::to_string(n.track->id.value) + ": " + wrong, {}};
  if (os != nullptr) assignOversampleRegions(ir.patch(), devs, wp, *os, lib);  // TX.group-oversample
  if (align != nullptr) *align = std::move(b.align);  // MX.5
  return std::move(ir.patch());
}
// ---- Rack chain params (T4.8): what the document derives for the lowered patch -------------------------------------

// GU.1: whether `dev`.`name` (a real param of a lowered device) is DRIVEN — a lowered wire into the
// param itself or an automation lane on it — so that its patch has its `curve` atom and its runtime param is the knob
// position (lowerSites' rule; lower.h "Modulation wires").
bool paramDriven(const Plan& pl, const TrackDevs& td, uint32_t dev, std::string_view name, const WirePlan& wp, uint32_t node) {
  const LDev& d = td[dev];
  if (d.callee == nullptr) return false;
  if (pl.laneOf(d.device->id, name) != 0) return true;
  for (const uint32_t wi : wp.wiresInto(node))
    if (const LWire& w = wp.wires[wi]; w.toDev == dev && !w.input && d.callee->nodeName(w.paramNode) == name) return true;
  return false;
}

// The params of plan node `index`'s blocks and of the cables into them.
void addBlockParams(const Project& doc, const Plan& pl, uint32_t index, std::vector<LoweredParam>& out, const Callees* lib,
                    const WirePlan& wp, const TrackDevs& td) {
  // T4.7: the depth of every Depth wire into this track (a param of the target's patch; MD.1: with its normalisation,
  // wire_depth.h — a polarity toggle rewrites the scale and offset, ProjectLink::applyDeviceParams).
  auto rangeOf = [&](const Wire& w) {
    if (lib != nullptr && lib->cables != nullptr)
      if (const auto r = lib->cables->ranges.find(w.id.value); r != lib->cables->ranges.end()) return r->second;
    return declaredRange(doc, w);
  };
  for (const uint32_t wi : wp.wiresInto(index))
    if (const LWire& w = wp.wires[wi]; w.wire->depth() && !w.input) {  // a Raw wire has no depth
      const std::string wid = std::to_string(w.wire->id.value);
      const DepthMap m = depthMap(rangeOf(*w.wire), w.wire->bipolar);
      out.push_back(LoweredParam{"wire" + wid + ":amount", index, "w" + wid, static_cast<float>(w.wire->amount),
                                 ParamRef::wireAmount(w.wire->id)});
      out.push_back(LoweredParam{"wire" + wid + ":scale", index, "wk" + wid, static_cast<float>(m.scale), std::nullopt});
      out.push_back(LoweredParam{"wire" + wid + ":offset", index, "wc" + wid, static_cast<float>(m.offset), std::nullopt});
    }
  // T4.1: every param of every lowered device (unconnected at the call: d<id>__<name> in the track patch).
  if (lib != nullptr) {
    for (uint32_t k = 0; k < td.size(); ++k) {
      const LDev& d = td[k];
      const std::string dev = std::to_string(d.device->id.value);
      if (d.remote) continue;  // IG.1-2: lowered (with its params) in its host's patch
      for (graph::NodeIndex v = 0; v < d.callee->nodeCount(); ++v) {
        if (d.callee->node(v).kind != graph::NodeKind::Param) continue;
        const std::string& name = d.callee->nodeName(v);
        // GU.1: a driven control's knob position (its curve atom maps it), else its value: the curve at the position,
        // evaluated here (lower.h "Modulation wires": an undriven control has no op).
        const graph::ParamDecl& decl = d.callee->paramDecl(v);
        if (!d.bypass && pl.isLiteral(d.device->id)) continue;  // GU.f4: a literal of the patch, no runtime param
        // FD.11 (lower.h "Lane tabs"): a value block with lane offsets is driven (its knob position, + each offset).
        const LaneTabs tabs = name == kValueParam ? laneTabsOf(lib, &pl, d) : LaneTabs{};
        const bool driven = !d.bypass && (tabs.lanes != 0 || paramDriven(pl, td, k, name, wp, index));
        const double value = driven ? paramPosition(*d.device, name, decl) : paramValue(*d.device, name, decl);
        out.push_back(LoweredParam{"dev" + dev + ":" + name + (driven ? std::string(kPositionKeySuffix) : std::string()), index,
                                   "d" + dev + "__" + name, static_cast<float>(value), ParamRef::device(d.device->id, name),
                                   driven});
        // FD.11: each lane offset its own runtime param (a position offset, −1 … 1). FD.12: so is each end of a spread.
        auto offsetParam = [&](const std::string& ln, double v) {
          out.push_back(LoweredParam{"dev" + dev + ":" + ln + std::string(kPositionKeySuffix), index, "d" + dev + "__" + ln,
                                     static_cast<float>(v), ParamRef::device(d.device->id, ln), true});
        };
        for (const auto& over : tabs.over) offsetParam(laneParamName(kValueParam, over.first), over.second->value);
        if (tabs.spread.on) {
          offsetParam(laneSpreadParamName(kValueParam, LaneSpreadPart::Lo), tabs.spread.lo);
          offsetParam(laneSpreadParamName(kValueParam, LaneSpreadPart::Hi), tabs.spread.hi);
          // SW-B-09: its fractions t i (values, not positions; the shape and seed edits that move them write them).
          const uint32_t seed = tabs.spread.shape == SpreadShape::Random ? tabs.spread.seed : 0u;  // (only Random reads it)
          for (uint32_t lane = 0; lane < tabs.lanes; ++lane) {
            const std::string ln = laneSpreadFractionName(kValueParam, lane);
            out.push_back(LoweredParam{"dev" + dev + ":" + ln, index, "d" + dev + "__" + ln,
                                       spreadFraction(tabs.spread.shape, tabs.lanes, seed, lane), std::nullopt});
          }
        }
      }
    }
  }
}

// ... and of its mixer. `live`: the track of every plan node whose mixer counts (VS.27: a kept plan's are of the project it serves
// now, CablePlan). The numbers that a kept plan may outlive (sameButMixers) are read here and in computeAudibility, nowhere else.
void addMixerParams(const Plan& pl, uint32_t index, std::span<const Track* const> live, const AudibilityMap& aud,
                    std::vector<LoweredParam>& out, const WirePlan& wp, bool sourceOff = false) {
  const Node& n = pl.nodes[index];
  const Track& t = *live[index];
  const std::string id = std::to_string(t.id.value);
  auto add = [&](const std::string& name, float v, std::optional<ParamRef> ref) {
    out.push_back(LoweredParam{id + ":" + name, index, name, v, ref});
  };
  add("volume", std::clamp(t.mixer.volumeDb, kMinVolumeDb, kMaxVolumeDb), ParamRef::track(ParamKind::TrackVolume, t.id));
  add("pan", std::clamp(t.mixer.pan, -1.0f, 1.0f), ParamRef::track(ParamKind::TrackPan, t.id));
  if (n.kind != Kind::Master) {
    const TrackAudibility* a = aud.find(t.id);
    add("gate", a == nullptr || a->output ? 1.0f : 0.0f, std::nullopt);
    add("sendGate", a == nullptr || a->sends ? 1.0f : 0.0f, std::nullopt);
    add("mute", t.mixer.mute ? 1.0f : 0.0f, ParamRef::track(ParamKind::TrackMute, t.id));
  }
  if (pl.hearsAudioIn(t) && !sourceOff)  // T6.1 / RT.2: the monitor gate (its ref: the monitor switch); FZ.5: none in a render
    add("monitor", monitorGate(t.mixer, pl.audioInOf(t) != nullptr), ParamRef::track(ParamKind::TrackMonitor, t.id));
  if (n.kind == Kind::Return) {
    for (const uint32_t wi : wp.wiresInto(index))  // FZ.6: a Send node's cable: closed with its track's sends by a solo
      if (const LWire& w = wp.wires[wi]; w.toBus) {
        const TrackAudibility* a = aud.find(pl.nodes[w.fromNode].track->id);
        const std::string name = busGateName(*w.wire);
        out.push_back(LoweredParam{id + ":" + name, index, name, a == nullptr || a->sends ? 1.0f : 0.0f, std::nullopt});
      }
    for (const SendLink& l : pl.sends) {
      if (l.to != index) continue;
      const TrackId from = pl.nodes[l.from].track->id;
      const Send* stored = storedSend(*live[l.from], t.id);
      const float level = stored != nullptr ? std::clamp(stored->levelDb, kMinVolumeDb, kMaxVolumeDb) : kMinVolumeDb;
      out.push_back(LoweredParam{std::to_string(from.value) + ":send:" + id, index, "send" + std::to_string(from.value),
                                 level, ParamRef::track(ParamKind::TrackSend, from, t.id)});
    }
  }
}

// ... and of its tuning nodes. `live`: the project whose tunings count (as addMixerParams: a kept plan has the nodes, not their
// values, sameButTuningValues).
void addTuningParams(const Plan& pl, uint32_t index, const Project& live, std::vector<LoweredParam>& out) {
  const Node& n = pl.nodes[index];
  for (size_t k = 0; k < n.tunings.size(); ++k) {  // tuning node params: one key per tuning, shared by its followers
    const TuningNode& node = n.tunings[k];
    const TuningSlot* slot = findTuning(live, node.id);
    const TuningDef& d = slot != nullptr ? slot->def : *node.def;
    const std::string i = std::to_string(k + 1);
    auto tuningParam = [&](const char* name, ParamKind kind, double v) {
      const ParamRange r = paramRange(kind);
      const ParamRef ref = ParamRef::tuning(kind, node.id);
      out.push_back(LoweredParam{paramKey(ref), index, name + i, static_cast<float>(std::clamp(v, r.min, r.max)), ref});
    };
    tuningParam("tref", ParamKind::TuningReference, d.referenceHz);
    if (const tuning::Edo* e = d.edo()) {
      tuningParam("tper", ParamKind::TuningEquave, e->equaveCents());
    } else {
      const tuning::MosParams& m = *d.mos();
      tuningParam("tper", ParamKind::MosPeriod, m.period);
      tuningParam("tgen", ParamKind::MosGenerator, m.generator);
      tuningParam("tst", ParamKind::MosStretch, m.octaveStretch);
    }
  }
}

// The tracks of the plan's own project, per plan node (addMixerParams).
std::vector<const Track*> tracksOf(const Plan& pl) {
  std::vector<const Track*> out(pl.nodes.size());
  for (size_t i = 0; i < out.size(); ++i) out[i] = pl.nodes[i].track;
  return out;
}

graph::TrackRole roleOf(Kind k) {
  switch (k) {
    case Kind::Midi: return graph::TrackRole::Instrument;
    case Kind::Group: return graph::TrackRole::Group;
    case Kind::Return: return graph::TrackRole::Return;
    case Kind::Master: return graph::TrackRole::Master;
    case Kind::Audio: return graph::TrackRole::Audio;
  }
  return graph::TrackRole::Audio;
}

// 64-bit FNV-1a over plain values.
struct Hasher {
  uint64_t h = 1469598103934665603ull;
  void bytes(const void* p, size_t n) noexcept {
    const auto* b = static_cast<const unsigned char*>(p);
    for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 1099511628211ull;
  }
  template <class T>
  void operator()(const T& v) noexcept {
    bytes(&v, sizeof v);
  }
  void str(std::string_view s) noexcept {
    (*this)(s.size());
    bytes(s.data(), s.size());
  }
  void constant(const graph::Constant& c) noexcept {
    (*this)(c.kind);
    (*this)(c.unit);
    (*this)(std::bit_cast<uint64_t>(c.literal));
  }
};

}  // namespace

uint32_t nodeIdFor(NodeRole role, uint32_t entity, uint32_t k) noexcept {
  if (role == NodeRole::Tap) {
    const uint64_t id = kTapNodeBase + static_cast<uint64_t>(entity) * kTapNodeSlots + k;
    return id < kMorePoolBase && k < kTapNodeSlots ? static_cast<uint32_t>(id) : 0u;
  }
  uint32_t r = static_cast<uint32_t>(role);
  if (role == NodeRole::Wire) {  // a wire id is no other entity's id: its slots span the three role spaces
    if (k >= kWireNodeSlots) return 0u;
    r = k / kEntityNodeSlots;
    k %= kEntityNodeSlots;
  }
  const uint64_t id = kEntityNodeBase + (static_cast<uint64_t>(entity) * 3 + r) * kEntityNodeSlots + k;
  return id < kTapNodeBase && k < kEntityNodeSlots ? static_cast<uint32_t>(id) : 0u;
}

dsp::Curve controlCurve(const Device& device, std::string_view param, const graph::ParamDecl& decl) noexcept {
  if (const dsp::Curve* c = device.curve(laneParamBase(param))) return *c;  // FD.10: a lane plays its control's curve
  return declaredCurve(decl);
}

double paramPosition(const Device& device, std::string_view param, const graph::ParamDecl& decl) noexcept {
  if (const DeviceValue* v = device.param(param)) return v->value;
  if (laneParamBase(param).size() != param.size()) return 0.0;  // FD.11: a lane without an offset: 0 (it is All)
  return dsp::curvePosition(declaredCurve(decl), decl.defaultValue.value(), 0.0);
}

double paramValue(const Device& device, std::string_view param, const graph::ParamDecl& decl) noexcept {
  return dsp::evalCurve(controlCurve(device, param, decl), paramPosition(device, param, decl));
}

namespace {
// Whether cable `w` into an active atom block `atom` decides a choice (PF.6).
bool intoChoice(std::string_view atom, const Wire& w) noexcept {
  return ((atom == "mux" || atom == "demux") && w.param == "index") || (atom == "select" && w.param == "cond");
}
// ... and whether it is a factor of a product (ZERO PRODUCT, lower.h).
bool intoProduct(std::string_view atom, const Wire& w) noexcept { return atom == "mul" && (w.param == "a" || w.param == "b"); }

thread_local uint64_t literalIndexes = 0;  // literalIndexesMade()

// GU.f4: what lowersAsLiteral says of every value block of a project, indexed once (plan() asks it of all of them).
struct LiteralIndex {
  std::unordered_map<uint32_t, std::vector<const Wire*>> from;  // device id → the wires out of it
  std::unordered_map<uint32_t, std::vector<const Wire*>> into;  // PF.6: device id → the wires into it
  std::unordered_set<uint32_t> driven;                          // devices a wire goes into
  std::unordered_set<uint32_t> laned;                           // devices with a lane on their `value`
  std::unordered_map<uint32_t, const Device*> devices;
  explicit LiteralIndex(const Project& p) {
    ++literalIndexes;
    const size_t wires = wiresOf(p).size();
    from.reserve(wires);
    driven.reserve(wires);
    into.reserve(wires);
    for (const Wire& w : wiresOf(p)) {
      if (w.from.valid()) from[w.from.value].push_back(&w);
      if (w.to.valid()) {
        driven.insert(w.to.value);
        into[w.to.value].push_back(&w);
      }
    }
    const uint32_t valueHash = deviceParamHash(kValueParam);
    forEachTrack(p, [&](const Track& t, const Track*) {
      for (const LanePtr& l : t.lanes)
        if (l->param.kind == ParamKind::DeviceParam && l->param.target == valueHash) laned.insert(l->param.owner);
      for (const DevicePtr& d : t.devices) devices.emplace(d->id.value, d.get());
    });
    // PF.6: the devices whose output reaches a choice's index through active atom blocks (literalIn's walk, once for
    // the whole project): a wire into an active mux / demux `index` or select `cond` marks its source; a marked active
    // atom block marks every device wired into it.
    std::vector<uint32_t> stack;
    auto mark = [&](uint32_t id) {
      if (choosing.insert(id).second) stack.push_back(id);
    };
    for (const Wire& w : wiresOf(p)) {
      if (!w.from.valid() || !w.to.valid() || w.toMixer()) continue;
      const Device* t = activeAtom(w.to.value);
      if (t == nullptr) continue;
      const std::string_view atom = atomDeviceName(*t);
      if (intoChoice(atom, w)) mark(w.from.value);
      // ZERO PRODUCT (lower.h): an off-at-zero block straight into a product drops what it is multiplied with.
      if (intoProduct(atom, w))
        if (const auto v = devices.find(w.from.value); v != devices.end() && v->second->setting(kValueOffAtZeroSetting) != nullptr)
          choosing.insert(w.from.value);
    }
    while (!stack.empty()) {
      const uint32_t at = stack.back();
      stack.pop_back();
      if (activeAtom(at) == nullptr) continue;  // the walk passes through active atom blocks only
      if (const auto in = into.find(at); in != into.end())
        for (const Wire* w : in->second)
          if (w->from.valid() && !w->toMixer()) mark(w->from.value);
    }
  }
  std::unordered_set<uint32_t> choosing;  // PF.6: see above
  const Device* activeAtom(uint32_t id) const {
    const auto t = devices.find(id);
    return t != devices.end() && t->second->active && isAtomDevice(*t->second) ? t->second : nullptr;
  }
};

// EQ.3: whether stepped / constant value block `d` wires straight into an atom block's `real const` input.
bool feedsConstIn(const LiteralIndex& ix, const Device& d) {
  const auto out = ix.from.find(d.id.value);
  if (out == ix.from.end()) return false;
  for (const Wire* w : out->second) {
    if (!w->to.valid() || w->toMixer() || w->port != kValueOutput) continue;
    const auto t = ix.devices.find(w->to.value);
    if (t != ix.devices.end() && t->second->active && atomConstInput(*t->second, w->param)) return true;
  }
  return false;
}

bool literalIn(const LiteralIndex& ix, const Device& d) {
  if (!isValueDevice(d) || !d.active) return false;
  const dsp::Curve* c = d.curve(kValueParam);  // the declared curve (linear 0 … 1) is neither stepped nor a constant
  const bool offAtZero = offAtZeroNow(d);        // LF.1 (model.h kValueOffAtZeroSetting): at 0, it chooses as a literal
  if (c == nullptr || !(c->step > 0.0 || c->min == c->max || offAtZero)) return false;
  if (ix.driven.count(d.id.value) != 0 || ix.laned.count(d.id.value) != 0) return false;  // driven
  if (offAtZero) return ix.choosing.count(d.id.value) != 0;
  // AU.dsp (RB-DY H4): an undriven constant is its literal wherever it goes (a module's `k.k(0)`, `- 3 dB`): its knob
  // cannot move it, the optimiser folds it, and the sleep plan knows its value (0 is 0: max(0, −inf) is silent).
  if (c->step <= 0.0 && c->min == c->max) return true;
  if (feedsConstIn(ix, d)) return true;  // EQ.3: a structural input's value
  // Forward through atom blocks to a choice's index (LiteralIndex::choosing: that walk, made once).
  return ix.choosing.count(d.id.value) != 0;
}

std::unordered_set<uint32_t> literalValueBlocks(const Project& p) {
  std::unordered_set<uint32_t> out;
  std::optional<LiteralIndex> ix;  // built at the first stepped or constant value block
  forEachDevice(p, [&](const Device& d, const Track&) {
    const dsp::Curve* c = isValueDevice(d) ? d.curve(kValueParam) : nullptr;
    if (c == nullptr || !(c->step > 0.0 || c->min == c->max || offAtZeroNow(d))) return;
    if (!ix) ix.emplace(p);
    if (literalIn(*ix, d)) out.insert(d.id.value);
  });
  return out;
}
}  // namespace

bool lowersAsLiteral(const Project& p, const Device& d) {
  const dsp::Curve* c = isValueDevice(d) ? d.curve(kValueParam) : nullptr;
  if (c == nullptr || !(c->step > 0.0 || c->min == c->max || offAtZeroNow(d))) return false;  // (before indexing the project)
  if (!d.active) return false;
  // OPT H2: LiteralIndex's answer for this one block (a knob step asks it twice or more; the index of a song of 78,000 cables takes over 10 ms).
  std::vector<const Wire*> out;
  bool driven = false;
  for (const Wire& w : wiresOf(p)) {
    if (w.from.valid() && w.from == d.id) out.push_back(&w);
    if (w.to.valid() && w.to == d.id) driven = true;
  }
  // The active block a cable goes into: nearly always one of the track that the last one was found in.
  const Track* home = nullptr;
  const auto activeAt = [&](DeviceId id) -> const Device* {
    const auto in = [id](const Track& t) -> const Device* {
      const auto at = std::find_if(t.devices.begin(), t.devices.end(), [id](const DevicePtr& x) { return x->id == id; });
      return at != t.devices.end() ? at->get() : nullptr;
    };
    const Device* x = home != nullptr ? in(*home) : nullptr;
    if (x == nullptr)
      forEachTrack(p, [&](const Track& t, const Track*) {
        if (x != nullptr) return;
        x = in(t);
        if (x != nullptr) home = &t;
      });
    return x != nullptr && x->active ? x : nullptr;
  };
  struct Into {
    const Wire* wire;
    const Device* atom;  // active
  };
  std::vector<Into> into;
  for (const Wire* w : out) {
    if (!w->to.valid() || w->toMixer()) continue;
    const Device* t = activeAt(w->to);
    if (t == nullptr) continue;
    // EQ.3: a block setting a const input is structural even when driven (the input takes its knob value).
    if (w->port == kValueOutput && atomConstInput(*t, w->param)) return true;
    if (isAtomDevice(*t)) into.push_back({w, t});
  }
  if (driven) return false;
  const uint32_t valueHash = deviceParamHash(kValueParam);
  bool laned = false;
  forEachTrack(p, [&](const Track& t, const Track*) {
    for (const LanePtr& l : t.lanes)
      laned = laned || (l->param.kind == ParamKind::DeviceParam && l->param.target == valueHash && l->param.owner == d.id.value);
  });
  if (laned) return false;
  if (!offAtZeroNow(d) && c->step <= 0.0 && c->min == c->max) return true;  // (literalIn: an undriven constant)
  // Forward through active atom blocks to a choice: the first of them are known.
  const bool zeroes = d.setting(kValueOffAtZeroSetting) != nullptr;
  std::vector<uint32_t> next;
  std::unordered_set<uint32_t> seen;
  for (const Into& x : into) {
    const std::string_view atom = atomDeviceName(*x.atom);
    if (intoChoice(atom, *x.wire) || (zeroes && intoProduct(atom, *x.wire))) return true;
    if (seen.insert(x.wire->to.value).second) next.push_back(x.wire->to.value);
  }
  if (next.empty()) return false;
  std::vector<std::pair<uint32_t, const Wire*>> from;  // every cable by the block it comes from
  from.reserve(wiresOf(p).size());
  for (const Wire& w : wiresOf(p))
    if (w.from.valid() && w.to.valid() && !w.toMixer()) from.emplace_back(w.from.value, &w);
  const auto before = [](const std::pair<uint32_t, const Wire*>& a, const std::pair<uint32_t, const Wire*>& b) { return a.first < b.first; };
  std::sort(from.begin(), from.end(), before);
  while (!next.empty()) {
    const std::pair<uint32_t, const Wire*> at{next.back(), nullptr};
    next.pop_back();
    const auto [lo, hi] = std::equal_range(from.begin(), from.end(), at, before);
    for (auto it = lo; it != hi; ++it) {
      const Wire& w = *it->second;
      if (seen.count(w.to.value) != 0 && !(w.param == "index" || w.param == "cond")) continue;
      const Device* t = activeAt(w.to);
      if (t == nullptr || !isAtomDevice(*t)) continue;
      if (intoChoice(atomDeviceName(*t), w)) return true;
      if (seen.insert(w.to.value).second) next.push_back(w.to.value);
    }
  }
  return false;
}

std::vector<DeviceId> blocksLoweringAsLiteral(const Project& p) {
  std::vector<DeviceId> out;
  const LiteralIndex ix(p);
  forEachDevice(p, [&](const Device& d, const Track&) {
    const dsp::Curve* c = isValueDevice(d) ? d.curve(kValueParam) : nullptr;
    if (c == nullptr || !(c->step > 0.0 || c->min == c->max || offAtZeroNow(d))) return;
    if (literalIn(ix, d) || (d.active && feedsConstIn(ix, d))) out.push_back(d.id);
  });
  return out;
}
uint64_t literalIndexesMade() noexcept { return literalIndexes; }

std::vector<dsp::CurvePreset> curvePresets(const dsp::Curve& d) {
  std::vector<dsp::CurvePreset> out;
  if (!(d.max > d.min) || d.step > 0.0) return out;
  if ((d.output == dsp::CurveOutput::None && d.min > 0.0) || d.preset == dsp::CurvePreset::Exp0)
    out.push_back(dsp::CurvePreset::Octave);
  out.push_back(dsp::CurvePreset::Exponential);
  out.push_back(dsp::CurvePreset::Logarithmic);
  out.push_back(dsp::CurvePreset::Linear);
  return out;
}

dsp::Curve curveWithPreset(const dsp::Curve& d, dsp::CurvePreset p) noexcept {
  if (p == d.preset) return d;
  if (p == dsp::CurvePreset::Octave && d.preset == dsp::CurvePreset::Exp0) return d;  // the declared exp0 law is its octave
  if (p == dsp::CurvePreset::Octave && !(d.output == dsp::CurveOutput::None && d.min > 0.0)) return d;
  dsp::Curve c = dsp::curvePreset(p, d.min, d.max);
  c.unit = d.unit;
  c.digits = d.digits;
  c.step = d.step;
  c.mode = d.mode;
  c.output = d.output;
  return c;
}

const graph::ParamDecl* findParamDecl(const graph::Patch& patch, std::string_view param) noexcept {
  const graph::ParamDecl* d = findAnyParamDecl(patch, param);
  return d != nullptr && d->kind == graph::Kind::Real ? d : nullptr;
}

const graph::ParamDecl* findAnyParamDecl(const graph::Patch& patch, std::string_view param) noexcept {
  for (NodeIndex n = 0; n < patch.nodeCount(); ++n)
    if (patch.node(n).kind == graph::NodeKind::Param && patch.nodeName(n) == param) return &patch.paramDecl(n);
  return nullptr;
}

uint64_t patchHash(const graph::Patch& p) noexcept {
  Hasher h;
  h.str(p.name());
  for (NodeIndex n = 0; n < p.nodeCount(); ++n) {
    const graph::Node& nd = p.node(n);
    h(nd.id.value);
    h(nd.kind);
    h(nd.atom);
    h(nd.numInputs);
    h(nd.numOutputs);
    h.str(p.nodeName(n));
    if (nd.region != 0) h(nd.region);  // TX.group-oversample (a patch without regions keeps its hash)
    switch (nd.kind) {
      case graph::NodeKind::Const: h.constant(p.constant(n)); break;
      case graph::NodeKind::Param: {
        const graph::ParamDecl& d = p.paramDecl(n);
        h.constant(d.defaultValue);
        h(d.hasRange);
        h.constant(d.rangeMin);
        h.constant(d.rangeMax);
        break;
      }
      case graph::NodeKind::Subcircuit: h.str(p.subcircuit(n).patch); break;
      default: break;
    }
    for (uint32_t i = 0; i < static_cast<uint32_t>(nd.numInputs) + nd.numOutputs; ++i) {
      const graph::PortType& t = p.portTypes()[nd.firstPort + i];
      h(t.kind);
      h(t.rate);
      h(t.poly);
      h(t.width);
    }
  }
  for (const graph::OversampleRegion& r : p.regions()) {  // TX.group-oversample: the oversampled groups
    h(r.factor);
    h.str(r.factorFrom);
    if (r.loop != 0) h(r.loop);  // OS.1
    for (const std::string& ph : r.phase) h.str(ph);
  }
  for (const graph::Wire& w : p.wires()) {
    h(p.node(w.from.node).id.value);
    h(w.from.port);
    h(p.node(w.to.node).id.value);
    h(w.to.port);
  }
  return h.h;
}

std::string patchText(const LoweredPatch& p) { return graph::print(p.patch); }

namespace {

// BR22.Q (lower.h "Audio In": Resampling): node b's output route, the groups and then the master; empty when it does
// not reach the master.
std::vector<uint32_t> masterRoute(const Plan& pl, uint32_t b) {
  std::vector<uint32_t> route;
  for (uint32_t k = pl.dest[b]; k != graph::kNone && route.size() <= pl.nodes.size(); k = pl.dest[k]) route.push_back(k);
  if (route.empty() || route.back() != pl.master) route.clear();
  return route;
}

// ... whether recording track `t`, on Resampling, needs the master without it now.
bool resamplesNow(const Track& t, bool recording, std::span<const TrackId> takes = {}) noexcept {
  return t.mixer.monitor == MonitorMode::In || (recording && (t.mixer.arm || std::find(takes.begin(), takes.end(), t.id) != takes.end()));
}

bool fromMaster(const Project& p, const Wire& w) noexcept {
  return w.toRecordInput() && w.fromMixerOut() && p.master && w.mixerOut == p.master->id;
}

}  // namespace

std::vector<ResampleShadow> resampleShadows(const Project& p, bool recording, std::span<const TrackId> takes) {
  std::vector<ResampleShadow> out;
  std::optional<Plan> pl;
  for (const Wire& w : wiresOf(p)) {
    if (!fromMaster(p, w)) continue;
    const Track* t = findTrackPtr(p, w.recordInput);
    if (t == nullptr || !resamplesNow(*t, recording, takes)) continue;
    if (!pl) pl = plan(p, nullptr, nullptr);
    const auto at = pl->indexOf.find(t->id.value);
    if (at == pl->indexOf.end()) continue;  // (not lowered)
    ResampleShadow s{t->id, {}};
    for (const uint32_t n : masterRoute(*pl, at->second)) s.route.push_back(pl->nodes[n].track->id);
    if (!s.route.empty()) out.push_back(std::move(s));
  }
  return out;
}

std::string shadowMetaPath(std::string_view path, TrackId by) { return std::string(path) + "#rs" + std::to_string(by.value); }
bool isShadowMetaPath(std::string_view path) noexcept { return path.find('#') != std::string_view::npos; }

float monitorGate(const Mixer& m, bool internalSource) noexcept {
  switch (m.monitor) {
    case MonitorMode::In: return 1.0f;
    case MonitorMode::Off: return 0.0f;
    case MonitorMode::Auto: break;
  }
  return m.arm && !internalSource ? 1.0f : 0.0f;
}

std::string paramKey(const ParamRef& ref) {
  switch (ref.kind) {
    case ParamKind::TrackVolume: return std::to_string(ref.owner) + ":volume";
    case ParamKind::TrackPan: return std::to_string(ref.owner) + ":pan";
    case ParamKind::TrackMute: return std::to_string(ref.owner) + ":mute";  // T3.17-fix3: its lane plays
    case ParamKind::TrackMonitor: return std::to_string(ref.owner) + ":monitor";  // T6.1: the gate it sets
    case ParamKind::TrackSend: return std::to_string(ref.owner) + ":send:" + std::to_string(ref.target);
    // The tuning node's params (T2.6-fix1).
    case ParamKind::TuningReference: return "tuning:" + std::to_string(ref.owner) + ":reference";
    case ParamKind::TuningEquave: return "tuning:" + std::to_string(ref.owner) + ":equave";
    case ParamKind::MosGenerator: return "tuning:" + std::to_string(ref.owner) + ":generator";
    case ParamKind::MosPeriod: return "tuning:" + std::to_string(ref.owner) + ":period";
    case ParamKind::MosStretch: return "tuning:" + std::to_string(ref.owner) + ":stretch";
    // T4.18
    case ParamKind::WireAmount: return "wire" + std::to_string(ref.owner) + ":amount";
    default: return {};  // solo is derived into the gates; a device param needs its name
  }
}

std::string paramKey(const AutomationLane& lane) {
  if (lane.param.kind == ParamKind::DeviceParam)
    return lane.paramName.empty() ? std::string() : "dev" + std::to_string(lane.param.owner) + ":" + lane.paramName;
  return paramKey(lane.param);
}

std::string paramKey(const Device* device, const AutomationLane& lane) {  // GU.1
  std::string k = paramKey(lane);
  if (lane.param.kind == ParamKind::DeviceParam && !k.empty() && device != nullptr) k += kPositionKeySuffix;
  return k;
}
std::string paramKey(const Project& p, const AutomationLane& lane) {
  return paramKey(lane.param.kind == ParamKind::DeviceParam ? findDevice(p, DeviceId{lane.param.owner}).device : nullptr, lane);
}

TuningId trackTuningSignal(const Project& p, const TrackPath& path) noexcept {
  const EffectiveTuning e = effectiveTuningRef(p, path);
  return e.main.valid() && e.def != nullptr && hasTuningSignal(*e.def) ? e.main : TuningId{};
}

std::vector<TuningId> trackTuningSignals(const Project& p, const TrackPath& path) {
  std::vector<TuningId> out;
  if (const TuningId t = trackTuningSignal(p, path); t.valid()) out.push_back(t);
  std::vector<TuningId> overrides;
  for (const ClipSlot& c : trackAt(p, path).clips) {
    if (!c.clip || c.clip->tuning.mode != TuningMode::Main) continue;
    const EffectiveTuning e = effectiveTuningRef(p, path, c.clip.get());
    if (e.main.valid() && e.def != nullptr && hasTuningSignal(*e.def)) overrides.push_back(e.main);
  }
  std::sort(overrides.begin(), overrides.end(), [](TuningId a, TuningId b) { return a.value < b.value; });
  for (const TuningId t : overrides)
    if (std::find(out.begin(), out.end(), t) == out.end()) out.push_back(t);
  return out;
}

uint32_t tuningNodeIndex(std::span<const TuningId> signals, TuningId t) noexcept {
  for (size_t i = 0; i < signals.size(); ++i)
    if (signals[i] == t) return static_cast<uint32_t>(i + 1);
  return 0;
}

WireVec busCables(const Project& p) {
  std::unordered_set<uint32_t> returns;
  for (const TrackPtr& r : p.returns)
    if (r->active) returns.insert(r->id.value);
  if (returns.empty()) return {};
  WireVec made;
  forEachTrack(p, [&](const Track& t, const Track*) {
    for (const DevicePtr& d : t.devices) {
      if (!d->active || !isBusDevice(*d)) continue;
      const TrackId bus = busOf(*d);
      if (!bus.valid() || !returns.count(bus.value)) continue;
      Wire w;
      w.id = WireId{d->id.value};
      if (isBusSendDevice(*d)) {
        w.from = d->id;
        w.mixer = bus;
        w.param = std::string(kMainPort);
        w.bus = true;
      } else {
        w.noteSource = bus;
        w.to = d->id;
        w.param = std::string(kBusReturnInput);
      }
      made.push_back(std::move(w));
    }
  });
  return made;
}

FrozenKeep frozenKeep(const Project& p, const Track& t) {
  // Nodes: each block's In side 2k and Out side 2k + 1 (one node for a block that is not a group: 2k), the source 2n.
  // Reverse edges (target -> source) among them; a cable to another track marks its source needed; needed spreads back.
  const auto n = static_cast<uint32_t>(t.devices.size());
  std::unordered_map<uint32_t, uint32_t> at;
  at.reserve(n);
  for (uint32_t k = 0; k < n; ++k) at.emplace(t.devices[k]->id.value, k);
  constexpr uint32_t kOut = graph::kNone;
  auto node = [&](DeviceId d, std::string_view port, bool target) -> uint32_t {
    const auto it = at.find(d.value);
    if (it == at.end()) return kOut;
    const uint32_t k = it->second;
    if (!isGroupDevice(*t.devices[k])) return 2 * k;
    // A group: its In terminal (output kGroupInPort) reads its main input; its main output reads its Out terminal.
    const bool outSide = target ? port == kGroupOutPort : port != kGroupInPort;
    return 2 * k + (outSide ? 1 : 0);
  };
  const uint32_t source = 2 * n;
  std::vector<std::vector<uint32_t>> back(2 * n + 1);
  std::vector<uint8_t> needed(2 * n + 1, 0);
  std::vector<uint32_t> work;
  for (const Wire& w : wiresOf(p)) {
    const uint32_t from = w.fromNoteSource() ? (w.noteSource == t.id ? source : kOut) : node(w.from, w.port, false);
    if (from == kOut) continue;  // from another track
    if (w.toMixer()) {
      if (w.mixer == t.id) continue;  // its own contribution
    } else if (const uint32_t to = node(w.to, w.param, true); to != kOut) {
      back[to].push_back(from);
      continue;
    }
    if (!needed[from]) {  // into another track
      needed[from] = 1;
      work.push_back(from);
    }
  }
  // FZ.5: a Send X block feeds its return without a stored cable: into another track as well.
  if (std::any_of(t.devices.begin(), t.devices.end(), [](const DevicePtr& d) { return isBusSendDevice(*d); }))
    for (const Wire& w : busCables(p))
      if (const uint32_t from = w.bus ? node(w.from, w.port, false) : kOut; from != kOut && !needed[from]) {
        needed[from] = 1;
        work.push_back(from);
      }
  while (!work.empty()) {
    const uint32_t v = work.back();
    work.pop_back();
    for (const uint32_t u : back[v])
      if (!needed[u]) {
        needed[u] = 1;
        work.push_back(u);
      }
  }
  std::vector<uint8_t> keep(n, 0);
  for (uint32_t k = 0; k < n; ++k) {
    if (!(needed[2 * k] || needed[2 * k + 1])) continue;
    keep[k] = 1;
    // A kept member keeps its enclosing groups (it runs per note as before), up to kMaxGroupDepth.
    DeviceId g = t.devices[k]->group;
    for (uint32_t depth = 0; g.valid() && depth < kMaxGroupDepth; ++depth) {
      const auto it = at.find(g.value);
      if (it == at.end()) break;
      keep[it->second] = 1;
      g = t.devices[it->second]->group;
    }
  }
  FrozenKeep out;
  out.source = needed[source] != 0;
  for (uint32_t k = 0; k < n; ++k)
    if (keep[k]) out.blocks.push_back(t.devices[k]->id);
  return out;
}

namespace {
// FZ.1 (lower.h "Frozen tracks"): the project with every frozen track that has a render lowered from it -- its blocks
// that do not keep running and its own mixer cables gone (the wires left out are listed: Inactive) -- and what lower()
// needs to know of them.
struct Frozen {
  std::unordered_map<uint32_t, uint32_t> slot;  // frozen track id -> its render's clip slot
  std::unordered_set<uint32_t> sourceOn;        // of those, the tracks whose own source still feeds another track
  std::vector<DeviceId> keep, gone;
  std::vector<WireId> dropped;
};

std::optional<Project> frozenProject(const Project& p, const LowerOptions& o, Frozen& fz) {
  std::vector<const Track*> frozen;
  forEachTrack(p, [&](const Track& t, const Track*) {
    if (t.frozen && t.active && (t.kind == TrackKind::Midi || t.kind == TrackKind::Audio)) frozen.push_back(&t);
  });
  if (frozen.empty()) return std::nullopt;
  std::unordered_map<uint32_t, TrackPtr> replaced;  // track id -> its frozen form
  std::unordered_set<uint32_t> gone;                // device ids not lowered
  for (const Track* t : frozen) {
    if (o.captureOwn && o.captureOwn(t->id)) continue;
    const uint32_t slot = o.frozenSlotOf(t->id);
    if (slot == graph::kNone) continue;
    FrozenKeep k = frozenKeep(p, *t);
    fz.slot.emplace(t->id.value, slot);
    if (k.source) fz.sourceOn.insert(t->id.value);
    std::unordered_set<uint32_t> kept;
    for (const DeviceId d : k.blocks) kept.insert(d.value);
    auto nt = std::make_shared<Track>(*t);
    nt->devices.clear();
    for (const DevicePtr& d : t->devices)
      if (kept.count(d->id.value) != 0) nt->devices.push_back(d);
      else gone.insert(d->id.value);
    fz.keep.insert(fz.keep.end(), k.blocks.begin(), k.blocks.end());
    replaced.emplace(t->id.value, std::move(nt));
  }
  if (replaced.empty()) return std::nullopt;
  Project q = p;
  std::function<void(std::vector<TrackPtr>&)> walk = [&](std::vector<TrackPtr>& list) {
    for (TrackPtr& t : list) {
      if (const auto it = replaced.find(t->id.value); it != replaced.end()) {
        t = it->second;
        continue;
      }
      if (t->children.empty()) continue;
      std::vector<TrackPtr> ch = t->children;
      walk(ch);
      if (ch != t->children) {
        auto nt = std::make_shared<Track>(*t);
        nt->children = std::move(ch);
        t = std::move(nt);
      }
    }
  };
  walk(q.tracks);
  if (q.wires != nullptr) {
    WireList rest = q.wires->without([&](const Wire& w) {
      // Its own mixer cables (from its source, or from a block of it: kept or gone) are the render.
      bool own = false;
      if (w.toMixer())
        if (const auto it = replaced.find(w.mixer.value); it != replaced.end())
          own = w.fromNoteSource() ? w.noteSource == w.mixer : findTrackPtr(p, w.mixer)->deviceIndex(w.from) >= 0;
      if (!own && (!w.from.valid() || gone.count(w.from.value) == 0) && (!w.to.valid() || gone.count(w.to.value) == 0)) return false;
      fz.dropped.push_back(w.id);
      return true;
    });
    if (!fz.dropped.empty()) q.wires = rest.empty() ? nullptr : std::make_shared<const WireList>(std::move(rest));
  }
  std::sort(fz.keep.begin(), fz.keep.end());
  for (const uint32_t d : gone) fz.gone.push_back(DeviceId{d});
  return q;
}

// TX.all-free: every wire's state, in id order: the planned ones and the main paths' links (Lowered: realised as the
// path's own connections; Inactive on a track that is not lowered).
std::vector<WireState> withLinks(std::vector<WireState> states, const Cables& c, const Plan& pl) {
  auto byId = [](const WireState& a, const WireState& b) { return a.id < b.id; };
  // SL.3 (lower.h "Replicated groups"): the document's cables only — a cable of a replicated group's inside is its
  // first instance's (the same id); one that carries nothing there (behind an unfed analyser) is Inactive.
  if (c.replicas.any()) {
    std::erase_if(states, [&](const WireState& s) { return c.replicas.synthetic(s.id.value); });
    for (const WireId w : c.replicas.dropped) states.push_back(WireState{w, WireStatus::Inactive});
    std::sort(states.begin(), states.end(), byId);
  }
  if (!c.links.empty()) {
    for (const auto& [w, t] : c.links)
      states.push_back(WireState{w, pl.indexOf.count(t.value) != 0 ? WireStatus::Lowered : WireStatus::Inactive});
    std::sort(states.begin(), states.end(), byId);
  }
  // AP.2 (lower.h "Note devices"): a wire into a note device plays as the wire it was joined into; its other wires
  // are not lowered.
  if (!c.notes.any) return states;
  const size_t n = states.size();
  for (const auto& [a, joined] : c.notes.aliases) {
    const auto it = std::lower_bound(states.begin(), states.begin() + static_cast<std::ptrdiff_t>(n), WireState{joined}, byId);
    WireState st = it != states.begin() + static_cast<std::ptrdiff_t>(n) && it->id == joined ? *it : WireState{joined, WireStatus::Inactive};
    st.id = a;
    states.push_back(st);
  }
  for (const WireId w : c.notes.dropped) states.push_back(WireState{w, WireStatus::Inactive});
  std::sort(states.begin(), states.end(), byId);
  return states;
}

// BR22.Q: `patch` as a LoweredPatch of graph track `id`: the previous lowering's object when its IR is the same (its
// unit is then not recompiled).
std::shared_ptr<const LoweredPatch> sharedPatch(graph::Patch patch, uint32_t id, const LoweredProject* previous) {
  auto made = std::make_shared<LoweredPatch>();
  made->hash = patchHash(patch);
  made->patch = std::move(patch);
  if (previous != nullptr)
    for (size_t j = previous->ownTracks; j < previous->graph.tracks.size() && j < previous->patches.size(); ++j)
      if (previous->graph.tracks[j].id == id && previous->patches[j]->hash == made->hash && previous->patches[j]->patch == made->patch)
        return previous->patches[j];
  return made;
}

// BR22.Q (lower.h "Audio In": Resampling): the capture of recording track B: what the shadow of the master gives (`in
// <port>`, every channel) as `rec`.
std::shared_ptr<const LoweredPatch> capturePatch(const std::string& port, uint32_t id, const LoweredProject* previous) {
  graph::Patch p("resample_take" + std::to_string(id));
  const NodeIndex in = p.addInput(port, graph::portType(graph::Kind::Infer, graph::Rate::Audio, graph::Poly::Global, graph::kWidthInfer));
  const NodeIndex rec = p.addExport("rec");
  p.connect(in, rec, 0);
  return sharedPatch(std::move(p), id, previous);
}

// BR22.Q: route track patch `from` as recording track `by`'s shadow (graph track `id`) plays it. The callees that name
// something with sound in it outside the image get copies that name the shadow's own: a plugin its second instance, a
// convolution or a stretcher its own sample slot (the same data: listed in `resources` as the original's is). The calls
// keep their ids, so params, state keys and automation are the original's. Nothing of the kind: `from` itself.
std::shared_ptr<const LoweredPatch> shadowPatch(const std::shared_ptr<const LoweredPatch>& from, const Project& q,
                                                const TrackDevs& devs, TrackId by, uint32_t id, const LowerOptions& o,
                                                graph::PatchLibrary* library, MetaPatches* patches,
                                                std::vector<LoweredProject::MetaResource>& resources,
                                                const LoweredProject* previous) {
  if (library == nullptr || patches == nullptr) return from;  // (no plugin and no engine anywhere)
  const size_t listed = resources.size();
  auto pluginCopy = [&](const std::string& name) -> std::optional<graph::Patch> {
    for (const LDev& d : devs.devs) {
      if (d.callee == nullptr || d.bypass || !isPluginDevice(*d.device) || d.callee->name() != name) continue;
      const DeviceLoc at = findDevice(q, d.device->id);
      if (at.device == nullptr) return std::nullopt;
      const uint32_t slot = o.shadowPluginSlotOf ? o.shadowPluginSlotOf(d.device->id, by) : kNoPluginSlot;
      const uint32_t latency = slot != kNoPluginSlot && o.shadowPluginLatencyOf ? o.shadowPluginLatencyOf(d.device->id, by) : 0u;
      return pluginCalleePatch(*at.device, exposedPluginParams(q, *at.track, *at.device), slot, latency);
    }
    return std::nullopt;
  };
  auto engineCopy = [&](const graph::Patch& callee) -> std::optional<graph::Patch> {
    std::optional<graph::Patch> copy;
    for (size_t r = 0; r < listed; ++r) {
      if (resources[r].slot == 0 || resources[r].request.kind != meta::ResourceKind::Sample ||
          !(resources[r].request.convolve || resources[r].request.stretch))
        continue;
      NodeIndex slotNode = graph::kNone;  // the const its atoms read their `sample` from (meta::Builder::slot)
      for (const graph::Wire& w : callee.wires())
        if (callee.node(w.from.node).kind == graph::NodeKind::Const && callee.node(w.to.node).kind == graph::NodeKind::Atom &&
            callee.inputName(w.to.node, w.to.port) == "sample" &&
            callee.constant(w.from.node).value() == static_cast<double>(resources[r].slot))
          slotNode = w.from.node;
      if (slotNode == graph::kNone) continue;
      LoweredProject::MetaResource own = resources[r];
      own.slot = o.metaSlotOf ? o.metaSlotOf(own.device, shadowMetaPath(own.path, by), own.request.index | (own.instance << 8)) : 0u;
      if (!copy) copy = callee;
      copy->setName(copy->name() + "__s" + std::to_string(own.slot));
      copy->constant(slotNode) = graph::Constant::real(static_cast<double>(own.slot));
      resources.push_back(std::move(own));
    }
    return copy;
  };
  std::unordered_map<std::string, std::string> renamed;  // callee → its copy ("" when it plays as it is)
  std::optional<graph::Patch> out;
  for (NodeIndex n = 0; n < from->patch.nodeCount(); ++n) {
    if (from->patch.node(n).kind != graph::NodeKind::Subcircuit) continue;
    const std::string& name = from->patch.subcircuit(n).patch;
    auto it = renamed.find(name);
    if (it == renamed.end()) {
      it = renamed.emplace(name, std::string()).first;
      const graph::Patch* callee = library->find(name);
      std::optional<graph::Patch> copy = pluginCopy(name);
      if (!copy && callee != nullptr) copy = engineCopy(*callee);
      if (copy && copy->name() != name) {
        it->second = copy->name();
        if (library->find(copy->name()) == nullptr) library->add(patches->patches.emplace_back(std::move(*copy)));
      }
    }
    if (it->second.empty()) continue;
    if (!out) {
      out = from->patch;
      out->setName(from->patch.name() + "__s" + std::to_string(id));  // (one unit may hold both: a name each)
    }
    out->setSubcircuitPatch(n, it->second);
  }
  return out ? sharedPatch(std::move(*out), id, previous) : from;
}
// Everything the params and the wires' states are read from, made once for both (it is nearly all of what either costs).
// It stays where it is made: its parts point at each other.
struct Planned {
  std::shared_ptr<const Cables> c;  // c->q: the project as lowered
  UserCallees uc;
  const Callees* lib = nullptr;     // null: no device library
  Plan pl;
  std::vector<TrackDevs> devs;
  std::vector<DeviceId> missing;    // LoweredProject::missingDevices
  WirePlan wp;

  // `library` null: no devices, only the mixers. `full`: with the engines' and the groups' own patches in the callee library though the project
  // has no cable (what a graph needs: lower()).
  Planned(std::shared_ptr<const Cables> cables, const graph::PatchLibrary* library, bool full, const TableOf* tables,
          const MetaSlotOf* metaSlotOf = nullptr, PluginLower plugins = {})
      : c(std::move(cables)) {
    full = full || !wiresOf(c->q).empty();
    if (library != nullptr) {
      uc = makeCallees(c->q, c, library, full, metaSlotOf, plugins);
      lib = &uc.callees;
    }
    pl = plan(c->q, tables, lib);
    devs = allDevices(pl, lib, &missing);
    if (lib != nullptr && full) {
      PortDeps deps(lib->lib);
      wp = planWires(c->q, pl, devs, deps, lib);
    }
  }
  Planned(const Planned&) = delete;
  Planned& operator=(const Planned&) = delete;

  std::vector<LoweredParam> params(const Project& p, const std::vector<TrackId>* soloed = nullptr) const {
    const AudibilityMap aud = computeAudibility(p, AudibilityOptions{true, soloed});
    const std::vector<const Track*> live = tracksIn(p);
    std::vector<LoweredParam> out;
    for (uint32_t i = 0; i < pl.nodes.size(); ++i) {
      addBlockParams(c->q, pl, i, out, lib, wp, devs[i]);
      addMixerParams(pl, i, live, aud, out, wp);
      addTuningParams(pl, i, p, out);
    }
    if (c->notes.any) noteDeviceParams(p, out);  // AP.2
    return out;
  }
  std::vector<LoweredParam> liveParams(const Project& p, const std::vector<TrackId>* soloed) const {
    const AudibilityMap aud = computeAudibility(p, AudibilityOptions{true, soloed});
    const std::vector<const Track*> live = tracksIn(p);
    std::vector<LoweredParam> out;
    for (uint32_t i = 0; i < pl.nodes.size(); ++i) {
      addMixerParams(pl, i, live, aud, out, wp);
      addTuningParams(pl, i, p, out);
    }
    return out;
  }
  std::vector<WireState> states() const { return withLinks(wp.states, *c, pl); }

private:
  // The tracks of `p` (the plan's project, or one it serves) by plan node.
  std::vector<const Track*> tracksIn(const Project& p) const {
    std::vector<const Track*> out = tracksOf(pl);
    forEachTrack(p, [&](const Track& t, const Track*) {
      if (const auto it = pl.indexOf.find(t.id.value); it != pl.indexOf.end()) out[it->second] = &t;
    });
    return out;
  }
};

// Tables for a plan that only params and states are read from: the index changes neither.
const TableOf& anyTable() {
  static const TableOf t = [](TuningId, const TuningDef&) { return 0u; };  // lint-static-ok: immutable
  return t;
}

}  // namespace

struct CablePlan::Impl {
  Project of;
  Planned made;
  std::vector<WireState> states;
  const DeviceLibrary* devices;
  Impl(const Project& p, const DeviceLibrary& library) : of(p), made(cablesOf(p, &library.library(), &library), &library.library(), true, &anyTable()), devices(&library) {
    if (!wiresOf(p).empty()) states = made.states();
  }
};

Result<LoweredProject> lower(const Project& doc, const LowerOptions& o, const LoweredProject* previous) { return lower(doc, o, previous, nullptr); }

Result<LoweredProject> lower(const Project& doc, const LowerOptions& o, const LoweredProject* previous, const CablePlan* shared) {
  if (!doc.master) return Error{ErrorCode::InvalidArgument, "lower: the project has no master", {}};
  if (o.library == nullptr) return Error{ErrorCode::InvalidArgument, "lower: no device library", {}};
  // WI.2 (lower.h "Cut wires"): the project without its cut wires (a copy only when one is cut).
  std::vector<WireId> cut;
  std::optional<Project> uncut;
  if (o.cutWires && doc.wires != nullptr) {
    for (const Wire& w : *doc.wires)
      if (o.cutWires(w.id)) cut.push_back(w.id);
    if (!cut.empty()) {
      WireList rest = doc.wires->without([&](const Wire& w) { return std::binary_search(cut.begin(), cut.end(), w.id); });
      uncut.emplace(doc);
      uncut->wires = rest.empty() ? nullptr : std::make_shared<const WireList>(std::move(rest));
    }
  }
  // FZ.1 (lower.h "Frozen tracks"): the frozen tracks with a render, lowered from it (a copy only when one has).
  Frozen fz;
  std::optional<Project> frozenDoc;
  const Project& in = uncut ? *uncut : doc;  // (RT.2: its Audio In cables are cablesOf's: Cables::audioIns)
  if (o.frozenSlotOf) frozenDoc = frozenProject(in, o, fz);
  // VS.27: the plan it is given, when it is this very project's and nothing asks for more than it holds: no cut or frozen part, no tables or
  // slots of the caller's (they are in the callees and the nodes), no second instance for a recording (it adds callees to the library).
  const Planned* given = nullptr;
  if (shared != nullptr && !o.cutWires && !o.frozenSlotOf && !o.tuningTableOf && !o.metaSlotOf && !o.pluginSlotOf && !o.pluginLatencyOf &&
      shared->impl_->devices == o.devices && shared->impl_->made.c->lanes.conflicts.empty() && shared->impl_->made.c->lanes.refused.empty() && shared->impl_->of == doc &&
      resampleShadows(doc, o.recording, o.takes).empty())
    given = &shared->impl_->made;
  // TX.all-free: the main paths, and the project as lowered (its other wires by name; lower.h "The main path").
  std::shared_ptr<const Cables> cables = given != nullptr ? given->c : cablesOf(frozenDoc ? *frozenDoc : in, o.library, o.devices);
  // SL.1 (lower.h "Lane cables" KINDS; lanes.h LaneWidths::conflicts): the cables on which mono lanes meet stereo lanes
  // are left out like cut wires — Refused / LaneKind — and the rest lowered again without them (error path only: a
  // project whose lane cables agree pays nothing).
  std::vector<WireId> kindCut;
  std::optional<Project> agreed;
  std::vector<WireId> controlCut;  // BR25.A2: LaneWidths::refused, in the same way
  if (!cables->lanes.conflicts.empty() || !cables->lanes.refused.empty()) {
    controlCut = cables->lanes.refused;
    for (const WireId w : cables->lanes.conflicts)
      if (!std::binary_search(controlCut.begin(), controlCut.end(), w)) kindCut.push_back(w);
    const Project& had = frozenDoc ? *frozenDoc : in;
    WireList rest = wiresOf(had).without([&](const Wire& w) { return std::binary_search(kindCut.begin(), kindCut.end(), w.id) || std::binary_search(controlCut.begin(), controlCut.end(), w.id); });
    agreed.emplace(had);
    agreed->wires = rest.empty() ? nullptr : std::make_shared<const WireList>(std::move(rest));
    cables = cablesOf(*agreed, o.library, o.devices);
  }
  const Project& p = agreed ? *agreed : frozenDoc ? *frozenDoc : in;
  const Project& q = cables->q;
  std::optional<Planned> fresh;
  if (given == nullptr) fresh.emplace(cables, o.library, true, &o.tuningTableOf, &o.metaSlotOf, PluginLower{&o.pluginSlotOf, &o.pluginLatencyOf});  // TMM.3 meta modules, VP.4 plugins
  const Planned& planned = given != nullptr ? *given : *fresh;
  const Callees* lib = planned.lib;
  const std::shared_ptr<graph::PatchLibrary>& combined = planned.uc.combined;  // BR22.Q: the shadows' own callees join them (its own plan only)
  const std::shared_ptr<MetaPatches>& ownPatches = planned.uc.meta;
  std::optional<Plan> bare;  // (without the tuning nodes that a shared plan has and nobody asked for)
  if (given != nullptr && std::any_of(planned.pl.nodes.begin(), planned.pl.nodes.end(), [](const Node& n) { return !n.tunings.empty(); })) {
    bare = planned.pl;
    for (Node& n : bare->nodes) n.tunings.clear();
  }
  const Plan& pl = bare ? *bare : planned.pl;
  const AudibilityMap aud = computeAudibility(q, AudibilityOptions{true});
  LoweredProject out;
  out.graph.library = lib->lib;
  out.userLibrary = combined;
  out.deviceErrors = planned.uc.errors;
  out.metaPatches = ownPatches;
  out.metaResources = planned.uc.metaResources;
  out.missingDevices = planned.missing;
  const std::vector<TrackDevs>& devs = planned.devs;
  const WirePlan& wp = planned.wp;  // T4.7
  const OsRegions os = oversampledGroups(q);  // TX.group-oversample
  out.wires = withLinks(wp.states, *cables, pl);
  if (!cut.empty() || !fz.dropped.empty() || !kindCut.empty() || !controlCut.empty()) {  // WI.2: the cut wires, Refused / Type; FZ.1: the frozen ones, Inactive
    for (const WireId w : cut) out.wires.push_back(WireState{w, WireStatus::Refused, WireRefusal::Type});
    for (const WireId w : fz.dropped) out.wires.push_back(WireState{w, WireStatus::Inactive});
    for (const WireId w : kindCut) out.wires.push_back(WireState{w, WireStatus::Refused, WireRefusal::LaneKind});  // SL.1
    for (const WireId w : controlCut) out.wires.push_back(WireState{w, WireStatus::Refused, WireRefusal::LaneControl});  // BR25.A2
    std::sort(out.wires.begin(), out.wires.end(), [](const WireState& a, const WireState& b) { return a.id < b.id; });
  }
  out.frozenKeep = std::move(fz.keep);
  const std::vector<const Track*> live = tracksOf(pl);
  std::vector<uint32_t> ownTaps;  // FZ.2: the captureOwn tracks' graph indices (`export own` gets a bus)
  std::vector<uint32_t> recTaps;  // RT.2: the audio tracks recording from a cable (`export rec` gets a bus)
  std::vector<uint32_t> captures;  // BR22.Q: the armed ones on Resampling that do not play it
  std::unordered_map<uint32_t, std::shared_ptr<const LoweredPatch>> prev;  // track id → its previous patch
  if (previous != nullptr)
    for (size_t j = 0; j < previous->trackIds.size(); ++j) prev.emplace(previous->trackIds[j].value, previous->patches[j]);
  for (uint32_t i = 0; i < pl.nodes.size(); ++i) {
    const Node& n = pl.nodes[i];
    bool voices = false;
    uint32_t polyphony = 0;
    int32_t steal = -1;
    // FZ.1: a frozen track lowered from its render; the freeze render's capture point.
    TrackMix mix;
    if (const auto it = fz.slot.find(n.track->id.value); it != fz.slot.end()) {
      mix.frozenSlot = it->second;
      mix.sourceOff = fz.sourceOn.count(n.track->id.value) == 0;
      mix.frozenMono = o.frozenMono && o.frozenMono(n.track->id);
    }
    mix.captureOwn = o.captureOwn && o.captureOwn(n.track->id);
    // T5.3: an audio track's clip slot (the engine's audio sequence it plays; LowerOptions::clipSlotOf).
    const bool clips = n.kind == Kind::Audio && !mix.sourceOff;
    const uint32_t clipSlot = clips && o.clipSlotOf ? o.clipSlotOf(n.track->id) : graph::kNone;
    if (clips && clipSlot == graph::kNone) out.withoutSlot.push_back(n.track->id);
    std::vector<graph::AlignSet> align;  // MX.5
    auto built = buildPatch(pl, i, o, devs[i], wp, voices, polyphony, steal, i, &out.taps, clipSlot, &out.metaResources, lib,
                            &out.curves, &os, &out.wireEnds, mix, &align);
    if (!built.ok()) return built.error();
    std::shared_ptr<const LoweredPatch> lp;
    const uint64_t hash = patchHash(built.value());
    if (const auto it = prev.find(n.track->id.value);
        it != prev.end() && it->second->hash == hash && it->second->patch == built.value()) {
      lp = it->second;  // the same IR: the same patch object, its unit is not recompiled
    } else {
      auto made = std::make_shared<LoweredPatch>();
      made->patch = std::move(built.value());
      made->hash = hash;
      lp = std::move(made);
    }
    out.patches.push_back(lp);
    out.trackIds.push_back(n.track->id);
    graph::ProjectTrack pt;
    pt.id = n.track->id.value;
    pt.name = n.track->name;
    pt.patch = &out.patches.back()->patch;
    if (!align.empty()) pt.align = std::make_shared<const std::vector<graph::AlignSet>>(std::move(align));  // MX.5
    // VP.4 (lower.h "Plugins"): an active instrument plugin on a MIDI track takes its notes as events (no voices).
    bool pluginNotes = false;
    if (n.kind == Kind::Midi)
      for (const DevicePtr& d : n.track->devices)
        pluginNotes = pluginNotes || (d->active && isPluginDevice(*d) && d->kind == DeviceKind::Instrument);
    // T4.1: a MIDI track without an active instrument is a plain audio track (no voices, no notes).
    pt.role = n.kind == Kind::Midi && !voices && !pluginNotes ? graph::TrackRole::Audio : roleOf(n.kind);
    pt.eventSlot = (voices || pluginNotes) && o.slotOf ? o.slotOf(n.track->id) : graph::kNone;
    pt.maxVoices = polyphony;  // T4.12-fix1 / IG.1-2: the voice contexts' voice count (0: the link's default)
    pt.steal = steal;          // IG.1-2: an instrument group's stealing (−1: the link's)
    // DR.1 (drum_kit.h): the choke groups of the track's drum pads, by key (its own pads: a kit played by another
    // track's notes runs with that track's voices and does not choke).
    if (voices)
      if (const Track* own = findTrackPtr(p, n.track->id)) pt.choke = drumChokeTable(p, *own);
    if (voices && pt.eventSlot == graph::kNone) out.withoutSlot.push_back(n.track->id);
    if (n.kind == Kind::Audio && !mix.sourceOff && !n.track->mixer.audioIn.none())  // T6.1 (RT.2: its slot)
      out.audioInputs.push_back(AudioInputBinding{n.track->id, n.track->mixer.audioIn, clipSlot != graph::kNone ? clipSlot : 0u});
    if (const Wire* a = n.kind == Kind::Audio && !mix.sourceOff ? pl.audioInOf(*n.track) : nullptr) {  // RT.2
      // BR22.Q: Resampling, not heard here: its own graph track captures it (below), and only while the track is armed.
      if (fromMaster(p, *a) && !pl.hearsAudioIn(*n.track) && !masterRoute(pl, i).empty()) {
        if (resamplesNow(*n.track, o.recording, o.takes)) captures.push_back(i);
      } else {
        recTaps.push_back(i);
      }
    }
    out.graph.tracks.push_back(std::move(pt));
    if (mix.captureOwn) ownTaps.push_back(i);
    addBlockParams(doc, pl, i, out.params, lib, wp, devs[i]);
    addMixerParams(pl, i, live, aud, out.params, wp, mix.sourceOff);
    addTuningParams(pl, i, p, out.params);
  }
  noteDeviceParams(p, out.params);  // AP.2
  out.master = pl.master;
  // Wires: outputs, then sends (wire order = summing order).
  using W = graph::WireKind;
  for (uint32_t i = 0; i < pl.nodes.size(); ++i)
    if (pl.dest[i] != graph::kNone) out.graph.wires.push_back({{i, "out"}, {pl.dest[i], "in"}, W::Audio});
  for (const SendLink& l : pl.sends) {
    const TrackId from = pl.nodes[l.from].track->id;
    out.graph.wires.push_back({{l.from, l.pre ? "pre" : "post"}, {l.to, "s" + std::to_string(from.value)}, W::Audio});
    if (l.delayed) out.delayedSends.push_back(DelayedSend{from, pl.nodes[l.to].track->id});
  }
  // T4.7: cross-track wires (the partition merges their units, unless that would join two instruments: a bus).
  // RT.2: whether graph track i's patch reads its Audio In cable (a frozen recording track's does not).
  auto readsCable = [&](uint32_t i) { return std::find(recTaps.begin(), recTaps.end(), i) != recTaps.end(); };
  for (const LWire& w : wp.wires)
    if (w.toRecord && !readsCable(w.toNode)) {
      continue;
    } else if (w.toNoteStage) {  // AP.2b: a bus of its own (no reader in the graph), its value read by the note stage
      const std::string m = "m" + std::to_string(w.wire->id.value);
      out.graph.taps.push_back({w.fromNode, m});
      out.noteMods.push_back(LoweredNoteMod{w.wire->id, w.fromNode, m});
    } else if (w.fromNode != w.toNode) {
      const std::string m = "m" + std::to_string(w.wire->id.value);
      // (TX.all-free-fix1: a cable into another track's mixer is an audio route, as a send is)
      // (DY.2: into another track's signal input a sidechain — compensated like audio; into a param modulation)
      // (RT.2: into an Audio In an audio route too: compensated, no unit merge)
      out.graph.wires.push_back({{w.fromNode, m}, {w.toNode, m}, w.toMixer || w.toRecord ? W::Audio : crossSidechain(w) ? W::Sidechain : W::Modulation, w.delayed || wp.align.count(w.wire->id.value) != 0});
    }
  // IG.1-2 (lower.h "Voice contexts"): a voice context lowered in its source's patch sends its output to the placeholder
  // on its home's path (an audio route, like a send).
  for (const WirePlan::Remote& r : wp.remotes)
    if (r.host != r.home) {
      const std::string port = remotePortName(devs[r.host][r.hostDev].device->id);
      out.graph.wires.push_back({{r.host, port}, {r.home, port}, W::Audio});
    }
  // FZ.2: the freeze render's capture points are buses too ("<id>:own": renderPass captures them).
  for (const uint32_t i : ownTaps) out.graph.taps.push_back({i, "own"});
  // RT.2 (lower.h "Audio In"): the Audio In cables from a mixer's output read that track's `post` export; the recording
  // tracks' capture points are buses ("<id>:rec": the recorder's internal sources).
  for (const Wire& w : cables->audioIns) {
    if (!w.fromMixerOut() || w.mixerOut == p.master->id) continue;  // (Resampling: below)
    const auto to = pl.indexOf.find(w.recordInput.value), from = pl.indexOf.find(w.mixerOut.value);
    if (to == pl.indexOf.end() || from == pl.indexOf.end() || !readsCable(to->second)) continue;
    out.graph.wires.push_back({{from->second, "post"}, {to->second, "m" + std::to_string(w.id.value)}, W::Audio});
  }
  // Resampling (lower.h "Audio In"): the master as it would be without the recording track B. Every group on B's output
  // route and the master are lowered again as SHADOW graph tracks (the same patch, the same params, each reading what
  // its original reads except what came from B's route: the previous shadow instead), and B reads the master's
  // shadow's `out`. Only while a track resamples; B reaching no master: the master's own `out` (B adds nothing to it).
  // BR22.Q: only while B is armed or monitors In; unless it does the latter, a capture track reads the shadow for it.
  out.ownTracks = static_cast<uint32_t>(out.graph.tracks.size());
  std::unordered_map<uint32_t, uint32_t> sourceOf;  // recording graph track → the graph track its source is in
  for (const LWire& w : wp.wires)
    if (w.toRecord && readsCable(w.toNode)) sourceOf[w.toNode] = w.fromNode;
  for (const Wire& w : cables->audioIns) {
    const auto to = pl.indexOf.find(w.recordInput.value);
    if (to == pl.indexOf.end()) continue;
    const uint32_t b = to->second;
    const bool apart = std::find(captures.begin(), captures.end(), b) != captures.end();
    if (!apart && !readsCable(b)) continue;
    const std::string m = "m" + std::to_string(w.id.value);
    if (w.fromMixerOut() && w.mixerOut != p.master->id) {
      if (const auto f = pl.indexOf.find(w.mixerOut.value); f != pl.indexOf.end()) sourceOf[b] = f->second;
      continue;
    }
    if (!w.fromMixerOut()) continue;
    const std::vector<uint32_t> route = masterRoute(pl, b);
    if (route.empty()) {
      out.graph.wires.push_back({{pl.master, "out"}, {b, m}, W::Audio});
      sourceOf[b] = pl.master;
      continue;
    }
    const size_t wires = out.graph.wires.size();
    uint32_t before = b;  // the route node before this one (B, then the previous shadow's original)
    uint32_t prevShadow = graph::kNone;
    for (size_t k = 0; k < route.size(); ++k) {
      const uint32_t n = route[k];
      const auto s = static_cast<uint32_t>(out.graph.tracks.size());
      graph::ProjectTrack st = out.graph.tracks[n];
      st.id = kShadowTrackBase | (pl.nodes[b].track->id.value << 6 & 0x3FFFFFC0u) | static_cast<uint32_t>(k & 63);
      st.name += " (resampled by " + pl.nodes[b].track->name + ")";
      st.shadow = true;  // AQ.8: its original writes the displays (a tap has one writer)
      std::shared_ptr<const LoweredPatch> sp =
          shadowPatch(out.patches[n], q, devs[n], pl.nodes[b].track->id, st.id, o, combined.get(), ownPatches.get(),
                      out.metaResources, previous);
      st.patch = &sp->patch;
      out.graph.tracks.push_back(std::move(st));
      out.patches.push_back(std::move(sp));
      out.trackIds.push_back(out.trackIds[n]);
      for (size_t i = 0; i < wires; ++i) {  // what n reads, without B's route (the previous shadow's out instead)
        graph::ProjectWire x = out.graph.wires[i];
        if (x.to.track != n) continue;
        if (x.from.track == before && x.from.port == "out" && x.to.port == "in") {
          if (prevShadow == graph::kNone) continue;
          x.from.track = prevShadow;
        }
        x.to.track = s;
        out.graph.wires.push_back(std::move(x));
      }
      const size_t params = out.params.size();
      for (size_t i = 0; i < params; ++i)
        if (out.params[i].track == n) {
          LoweredParam dup = out.params[i];
          dup.track = s;
          out.params.push_back(std::move(dup));
        }
      before = n;
      prevShadow = s;
    }
    if (apart) {  // BR22.Q: the capture, a unit of its own
      const auto c = static_cast<uint32_t>(out.graph.tracks.size());
      graph::ProjectTrack ct;
      ct.id = kShadowTrackBase | (pl.nodes[b].track->id.value << 6 & 0x3FFFFFC0u) | kCapturePosition;
      ct.name = pl.nodes[b].track->name + " (take)";
      ct.shadow = true;
      std::shared_ptr<const LoweredPatch> cp = capturePatch(m, ct.id, previous);
      ct.patch = &cp->patch;
      out.graph.tracks.push_back(std::move(ct));
      out.patches.push_back(std::move(cp));
      out.trackIds.push_back(pl.nodes[b].track->id);
      out.graph.wires.push_back({{prevShadow, "out"}, {c, m}, W::Audio});
      out.audioInTaps.push_back({pl.nodes[b].track->id, c, prevShadow});
      continue;
    }
    out.graph.wires.push_back({{prevShadow, "out"}, {b, m}, W::Audio});
    sourceOf[b] = prevShadow;
  }
  for (uint32_t i = 0; i < pl.nodes.size(); ++i)  // BR.K: every gated track's meter point (gainStages)
    if (pl.nodes[i].kind != Kind::Master) out.graph.taps.push_back({i, "meter"});
  // VS.1: every track that is routed somewhere has a bus for its `out` (the Visualizer's sources: ProjectLayout::busView).
  // It has one already where another unit reads it; this adds the members of a merged unit (a cycle), and nothing else.
  std::vector<uint8_t> routed(pl.nodes.size(), 0);
  for (const graph::ProjectWire& w : out.graph.wires)
    if (w.from.track < routed.size() && w.from.port == "out") routed[w.from.track] = 1;
  for (uint32_t i = 0; i < pl.nodes.size(); ++i)
    if (routed[i] != 0 && pl.nodes[i].kind != Kind::Master) out.graph.taps.push_back({i, "out"});
  for (const LoweredProject::AudioInTap& t : out.audioInTaps) out.graph.taps.push_back({t.track, "rec"});  // BR22.Q: the captures
  for (const uint32_t i : recTaps) {
    out.graph.taps.push_back({i, "rec"});
    const auto it = sourceOf.find(i);
    out.audioInTaps.push_back({pl.nodes[i].track->id, i, it != sourceOf.end() ? it->second : graph::kNone});
  }
  out.graph.output = {pl.master, "out"};
  // SL.3 (lower.h "Replicated groups"): what names a cable or a block names the DOCUMENT's — a lane instance's copy is
  // the cable / block it copies; a helper cable is the cable it is part of, or every cable into the block it serves (the
  // lane cable into the group, the cables into a control).
  out.replicaBase = cables->replicas.base;  // MX.19
  out.replicaHelperBase = cables->replicas.helperBase;
  if (const LaneReplicas& reps = cables->replicas; reps.any()) {
    std::vector<WireEnd> ends;
    ends.reserve(out.wireEnds.size());
    for (WireEnd e : out.wireEnds) {
      const uint32_t id = e.wire.value;
      if (!reps.synthetic(id)) {
        ends.push_back(e);
      } else if (!reps.helper(id)) {
        e.wire = WireId{reps.original(id)};
        ends.push_back(e);
      } else if (const uint32_t anchor = reps.anchorOf(id); anchor != 0) {
        if (findWire(p, WireId{anchor}) != nullptr) {
          e.wire = WireId{anchor};
          ends.push_back(e);
        } else {
          for (const Wire& w : wiresOf(p))
            if (w.to.value == anchor && !w.toMixer() && !w.toRecordInput() && w.param != kGroupOutPort) {
              e.wire = w.id;
              ends.push_back(e);
            }
        }
      }
    }
    out.wireEnds = std::move(ends);
    for (DeviceId& d : out.missingDevices) d = DeviceId{reps.original(d.value)};
    std::sort(out.missingDevices.begin(), out.missingDevices.end());
    out.missingDevices.erase(std::unique(out.missingDevices.begin(), out.missingDevices.end()), out.missingDevices.end());
  }
  // GU.1: without the link's slots the lowering numbered its driven controls' slots itself: it owns them (the graph
  // carries them to whoever compiles it).
  if (!o.curveSlotOf && !out.curves.empty()) {
    auto owned = std::make_shared<std::vector<std::unique_ptr<dsp::CurveSlot>>>();
    out.graph.curveSlots.assign(out.curves.size() + 1, nullptr);
    for (const CurveSite& c : out.curves) {
      if (c.slot == 0 || c.slot >= out.graph.curveSlots.size()) continue;
      owned->push_back(std::make_unique<dsp::CurveSlot>(dsp::compileCurve(c.curve)));
      out.graph.curveSlots[c.slot] = owned->back().get();
    }
    out.graph.curveOwner = std::move(owned);
  }
  return out;
}

namespace {

// Whether `b` is `a` but for the numbers of its mixers that a param carries: volume, pan, mute, solo, arm and the levels of its stored
// sends (which sends there are and whether they are pre-fader stay the same).
bool sameButMixers(const TrackPtr& a, const TrackPtr& b) {
  if (a == b) return true;
  if (a == nullptr || b == nullptr || a->children.size() != b->children.size()) return false;
  Mixer m = b->mixer;
  m.volumeDb = a->mixer.volumeDb, m.pan = a->mixer.pan;
  m.mute = a->mixer.mute, m.solo = a->mixer.solo, m.arm = a->mixer.arm;
  if (m.sends.size() != a->mixer.sends.size()) return false;
  for (size_t i = 0; i < m.sends.size(); ++i) m.sends[i].levelDb = a->mixer.sends[i].levelDb;
  if (!(m == a->mixer)) return false;
  for (size_t i = 0; i < a->children.size(); ++i)
    if (!sameButMixers(a->children[i], b->children[i])) return false;
  Track rest = *b;
  rest.mixer = a->mixer;
  rest.children = a->children;
  return rest == *a;
}
bool sameButMixers(const std::vector<TrackPtr>& a, const std::vector<TrackPtr>& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i)
    if (!sameButMixers(a[i], b[i])) return false;
  return true;
}
// Whether a plan of one of the two has the tuning nodes of the other: the same tunings, of the same kind (it decides which params a
// node has), with a signal or without one in both. Their values are only read for params (addTuningParams).
bool sameButTuningValues(const TuningList& a, const TuningList& b) {
  return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const TuningSlotPtr& x, const TuningSlotPtr& y) {
    return x == y || (x->id == y->id && x->def.system.index() == y->def.system.index() && hasTuningSignal(x->def) == hasTuningSignal(y->def));
  });
}

}  // namespace

namespace {
thread_local uint64_t plansMade = 0, plansFreed = 0;  // cablePlansMade(), cablePlansFreed()
}
CablePlan::CablePlan(const Project& p, const DeviceLibrary& devices) : impl_(std::make_unique<const Impl>(p, devices)) { ++plansMade; }
uint64_t cablePlansMade() noexcept { return plansMade; }
CablePlan::~CablePlan() { ++plansFreed; }
uint64_t cablePlansFreed() noexcept { return plansFreed; }

bool CablePlan::serves(const Project& p) const {
  const Project& a = impl_->of;
  if (&p == &a) return true;
  if (!sameButMixers(a.tracks, p.tracks) || !sameButMixers(a.returns, p.returns) || !sameButMixers(a.master, p.master)) return false;
  if (!sameButTuningValues(*a.tunings, *p.tunings)) return false;
  Project rest = p;
  rest.tracks = a.tracks, rest.returns = a.returns, rest.master = a.master, rest.tunings = a.tunings;
  return rest == a;
}

bool paramsStayBut(const Project& before, const Project& after, const ChangeSet& c) {
  if (c.structural() || (c.has(kChangeParam) && c.params.empty())) return false;
  // (A spread's shape and seed are what its fractions are made of: params of their own, SW-B-09.)
  static const uint32_t kShape = deviceParamHash(laneSpreadParamName(kValueParam, LaneSpreadPart::Shape));  // lint-static-ok: immutable
  static const uint32_t kSeed = deviceParamHash(laneSpreadParamName(kValueParam, LaneSpreadPart::Seed));    // lint-static-ok: immutable
  for (const ParamRef& r : c.params) {
    switch (r.kind) {
      case ParamKind::TrackVolume:
      case ParamKind::TrackPan:
      case ParamKind::TrackMute:
      case ParamKind::TrackSolo:
      case ParamKind::TrackArm: break;
      case ParamKind::TrackSend: {  // a level alone (sameButMixers): one that was not stored, or is no more, may be another cable of the graph
        const Track *a = findTrackPtr(before, TrackId{r.owner}), *b = findTrackPtr(after, TrackId{r.owner});
        const Send* x = a != nullptr ? storedSend(*a, TrackId{r.target}) : nullptr;
        const Send* y = b != nullptr ? storedSend(*b, TrackId{r.target}) : nullptr;
        if (x == nullptr || y == nullptr || x->preFader != y->preFader) return false;
        break;
      }
      case ParamKind::TuningReference:
      case ParamKind::TuningEquave:
      case ParamKind::MosGenerator:
      case ParamKind::MosPeriod:
      case ParamKind::MosStretch: break;  // (below)
      case ParamKind::WireAmount: {  // a depth; with a polarity the cable's scale and offset are other ones
        const Wire *a = findWire(before, WireId{r.owner}), *b = findWire(after, WireId{r.owner});
        if (a == nullptr || b == nullptr || a->bipolar != b->bipolar) return false;
        break;
      }
      case ParamKind::DeviceParam: {
        if (r.target == kShape || r.target == kSeed) return false;
        // The block, by the tracks the edit touched (a search through the song at every step of a knob else), at the same place in both.
        const Device *a = nullptr, *b = nullptr;
        for (const TrackId id : c.tracks) {
          const Track *x = findTrackPtr(before, id), *y = findTrackPtr(after, id);
          if (x == nullptr || y == nullptr || x->devices.size() != y->devices.size()) continue;
          for (size_t i = 0; i < y->devices.size() && b == nullptr; ++i)
            if (y->devices[i]->id.value == r.owner) a = x->devices[i].get(), b = y->devices[i].get();
          if (b != nullptr) break;
        }
        // Its curves say its range too, and with it how the cables out of it are normalised (declaredRange). A plugin has the params it
        // shows, a note device's are not in its callee.
        if (b == nullptr || a->id != b->id || !(a->curves == b->curves) || isPluginDevice(*b) || isNoteDevice(*b)) return false;
        break;
      }
      default: return false;  // a monitor switch (Plan::hearsAudioIn), a nested meta module's
    }
  }
  return before.tunings == after.tunings || sameButTuningValues(*before.tunings, *after.tunings);
}

std::vector<LoweredParam> CablePlan::params(const Project& p, const std::vector<TrackId>* soloed) const {
  return impl_->made.params(p, soloed);
}
std::vector<LoweredParam> CablePlan::liveParams(const Project& p, const std::vector<TrackId>* soloed) const {
  return impl_->made.liveParams(p, soloed);
}
const std::vector<WireState>& CablePlan::wireStates() const noexcept { return impl_->states; }

LowerOptions viewLowerOptions(const DeviceLibrary* devices) {
  static const graph::PatchLibrary kNone;  // lint-static-ok: immutable
  LowerOptions o;
  o.library = devices != nullptr ? &devices->library() : &kNone;
  o.devices = devices;
  return o;
}

std::shared_ptr<const CablePlan> CablePlans::of(const Project& p, const DeviceLibrary& devices) {
  if (last_ == nullptr || devices_ != &devices || !last_->serves(p)) {
    last_ = nullptr;  // (not two at a time)
    last_ = std::make_shared<const CablePlan>(p, devices);
    devices_ = &devices;
  }
  return last_;
}

std::shared_ptr<const CablePlan> CablePlans::take(std::shared_ptr<const CablePlan> plan, const DeviceLibrary& devices) {
  devices_ = &devices;
  return std::exchange(last_, std::move(plan));
}

std::vector<LoweredParam> lowerParams(const Project& p, bool tuningNodes, const graph::PatchLibrary* library) {
  return Planned(cablesOf(p, library, nullptr), library, false, tuningNodes ? &anyTable() : nullptr).params(p);
}

std::vector<LoweredParam> lowerParams(const Project& p, bool tuningNodes, const DeviceLibrary& devices, const std::vector<TrackId>* soloed) {
  return Planned(cablesOf(p, &devices.library(), &devices), &devices.library(), false, tuningNodes ? &anyTable() : nullptr).params(p, soloed);
}

// ---- AP.2: note chains (lower.h "Note devices") ---------------------------------------------------------------------

bool LoweredNoteChain::sameStructure(const LoweredNoteChain& o) const noexcept {
  if (track != o.track || stages.size() != o.stages.size()) return false;  // (AP.2b: the degree table is not structure)
  for (size_t i = 0; i < stages.size(); ++i) {
    const LoweredNoteStage& a = stages[i];
    const LoweredNoteStage& b = o.stages[i];
    if (a.device != b.device || a.type != b.type || a.values.size() != b.values.size() || a.runtime.size() != b.runtime.size())
      return false;
    for (size_t k = 0; k < a.runtime.size(); ++k)
      if (a.runtime[k].param != b.runtime[k].param || a.runtime[k].key != b.runtime[k].key ||
          a.runtime[k].scale != b.runtime[k].scale || a.runtime[k].offset != b.runtime[k].offset ||
          a.runtime[k].taper != b.runtime[k].taper || a.runtime[k].mods != b.runtime[k].mods)
        return false;
    const NoteDeviceType* t = findNoteDeviceType(a.type);
    for (size_t k = 0; k < a.values.size(); ++k)  // the structural values (a runtime one plays its slot)
      if ((t == nullptr || k >= t->params.size() || !t->params[k].runtime) && a.values[k] != b.values[k]) return false;
  }
  return true;
}

bool LoweredNoteChain::sameDrum(const LoweredNoteChain& o, size_t i) const noexcept {  // DR.3
  if (i >= stages.size() || i >= o.stages.size()) return false;
  const auto& a = stages[i].drum;
  const auto& b = o.stages[i].drum;
  return a == b || (a != nullptr && b != nullptr && *a == *b);
}

namespace {

// The degree table of `def` (lower.h NoteDegreeTable; false: it does not build).
bool degreeTable(const TuningDef& def, NoteDegreeTable& out) {
  Result<tuning::Tuning> t = buildTuning(def);
  if (!t.ok()) return false;
  int32_t n = 0;
  if (const tuning::Edo* e = t->edo()) n = static_cast<int32_t>(e->n());
  else if (const tuning::Mos* m = t->mos()) n = m->size();
  else if (const tuning::Scale* sc = t->scale()) n = sc->size();
  if (n <= 0 || n > 4096) return false;
  const double ref = t->referenceHz();
  if (!(ref > 0.0) || !std::isfinite(ref)) return false;
  auto centsOf = [&](int32_t degree, int32_t eq) -> std::optional<double> {
    const std::optional<double> hz = tuning::resolveHzDouble(tuning::PitchId::fromDegree(degree, eq), *t, {});
    if (!hz || !(*hz > 0.0)) return std::nullopt;
    return 1200.0 * std::log2(*hz / ref);
  };
  NoteDegreeTable r;
  r.cents.assign(static_cast<size_t>(n), 0.0);
  for (int32_t k = 0; k < n; ++k) {  // AP.8a: degree 0 too (the reference need not sit on it)
    const std::optional<double> c = centsOf(k, 0);
    if (!c) return false;
    r.cents[static_cast<size_t>(k)] = *c;
  }
  const std::optional<double> e = centsOf(0, 1);
  if (!e || !(*e - r.cents[0] > 0.0)) return false;
  r.equaveCents = *e - r.cents[0];
  r.referenceHz = ref;
  out = std::move(r);
  return true;
}

}  // namespace

bool noteDegreeTable(const TuningDef& def, NoteDegreeTable& out) { return degreeTable(def, out); }

std::vector<LoweredNoteChain> lowerNoteChains(const Project& p) {
  std::vector<LoweredNoteChain> out;
  bool any = false;
  forEachDevice(p, [&](const Device& d, const Track&) { any = any || isNoteDevice(d); });
  if (!any) return out;
  const MainLinks links(p);
  auto chainOf = [&](const Track& t) {
    bool has = false;
    for (const DevicePtr& d : t.devices) has = has || (d->active && isNoteDevice(*d));
    if (!has) return;
    const MainPath path = mainPath(t, links);
    LoweredNoteChain c;
    c.track = t.id;
    for (const ChainStage& st : chainStages(p, flowOrder(t, path), true, true, &path)) {
      const NoteDeviceType* type = noteDeviceTypeOf(*st.device);
      if (type == nullptr || st.offPath || st.in != type->in) continue;
      LoweredNoteStage s;
      s.device = st.device->id;
      s.type = type->id;
      s.kind = type->stage;
      if (s.kind == NoteStageKind::DrumSequencer) s.drum = drumSeqImage(p, t.id, st.device->id);  // DR.3
      const std::string dev = std::to_string(st.device->id.value);
      std::vector<const Wire*> into;  // AP.2b: the wires into its params
      for (const Wire& w : wiresOf(p))
        if (!w.toMixer() && w.to == st.device->id && w.param != kMainPort) into.push_back(&w);
      for (size_t k = 0; k < type->params.size(); ++k) {
        const NoteParamSpec& sp = type->params[k];
        s.values.push_back(noteDeviceValue(*st.device, sp));
        if (!sp.runtime) continue;
        LoweredNoteStage::Slot slot;
        slot.param = static_cast<uint32_t>(k);
        slot.key = "dev" + dev + ":" + sp.name + std::string(kPositionKeySuffix);
        slot.scale = sp.isBool ? 1.0f : static_cast<float>(sp.max - sp.min);
        slot.offset = sp.isBool ? 0.0f : static_cast<float>(sp.min);
        slot.taper = sp.isBool ? 0.0f : static_cast<float>(sp.taper);
        if (!sp.isBool)  // AP.2b: the cables into it (each a bus value; one that did not lower adds nothing)
          for (const Wire* w : into)
            if (w->param == sp.name) slot.mods.push_back(w->id);
        s.runtime.push_back(std::move(slot));
      }
      c.stages.push_back(std::move(s));
    }
    if (c.stages.empty()) return;
    if (const std::optional<TrackPath> at = findTrack(p, t.id)) {
      const EffectiveTuning et = effectiveTuningRef(p, *at);
      c.tuning = et.main;
      if (et.def != nullptr) (void)degreeTable(*et.def, c.trackTable);  // (one that does not build: none, 12-EDO)
      c.signals = trackTuningSignals(p, *at);  // AP.8a (H4): a table per tuning node, in node order
      c.nodes.resize(c.signals.size());
      for (size_t i = 0; i < c.signals.size(); ++i)
        if (const TuningSlot* ts = findTuning(p, c.signals[i])) (void)degreeTable(ts->def, c.nodes[i]);
    }
    out.push_back(std::move(c));
  };
  // The lowered MIDI tracks: active, not inside a switched-off group (lower.h: left out with their members).
  std::function<void(const std::vector<TrackPtr>&)> walk = [&](const std::vector<TrackPtr>& list) {
    for (const TrackPtr& t : list) {
      if (!t->active) continue;
      if (t->kind == TrackKind::Midi) chainOf(*t);
      walk(t->children);
    }
  };
  walk(p.tracks);
  return out;
}

std::vector<WireState> wireStates(const Project& p, const graph::PatchLibrary& library) {
  if (wiresOf(p).empty()) return {};
  return Planned(cablesOf(p, &library, nullptr), &library, false, nullptr).states();
}

std::vector<WireState> wireStates(const Project& p, const DeviceLibrary& devices) {
  if (wiresOf(p).empty()) return {};
  return Planned(cablesOf(p, &devices.library(), &devices), &devices.library(), false, nullptr).states();
}

std::vector<WireState> wireStates(const Project& p, const DeviceLibrary& devices,
                                  const std::function<uint32_t(TrackId)>& frozenSlotOf) {
  if (!frozenSlotOf || wiresOf(p).empty()) return wireStates(p, devices);
  LowerOptions o;
  o.frozenSlotOf = frozenSlotOf;
  Frozen fz;
  const std::optional<Project> q = frozenProject(p, o, fz);
  if (!q) return wireStates(p, devices);
  std::vector<WireState> states = wireStates(*q, devices);
  for (const WireId w : fz.dropped) states.push_back(WireState{w, WireStatus::Inactive});
  std::sort(states.begin(), states.end(), [](const WireState& a, const WireState& b) { return a.id < b.id; });
  return states;
}

FrozenParts frozenParts(const Project& p, const std::function<uint32_t(TrackId)>& frozenSlotOf) {
  if (!frozenSlotOf) return {};
  LowerOptions o;
  o.frozenSlotOf = frozenSlotOf;
  Frozen fz;
  if (!frozenProject(p, o, fz)) return {};
  std::sort(fz.gone.begin(), fz.gone.end());
  std::sort(fz.dropped.begin(), fz.dropped.end());
  return {std::move(fz.gone), std::move(fz.dropped)};
}

bool playsTheseRenders(const LoweredProject& low, const std::function<uint32_t(TrackId)>& frozenSlotOf) {
  for (size_t i = 0; i < low.ownTracks && i < low.patches.size() && i < low.trackIds.size(); ++i) {
    const graph::Patch& patch = low.patches[i]->patch;
    const std::optional<graph::NodeIndex> at = patch.indexOf(graph::NodeId{kFrozenSlot});
    if (at && (!frozenSlotOf || frozenSlotOf(low.trackIds[i]) != static_cast<uint32_t>(patch.constant(*at).literal))) return false;
  }
  return true;
}

std::vector<DelayedSend> delayedSends(const Project& p) {
  const Plan pl = plan(p, nullptr, nullptr);
  std::vector<DelayedSend> out;
  for (const SendLink& l : pl.sends)
    if (l.delayed) out.push_back(DelayedSend{pl.nodes[l.from].track->id, pl.nodes[l.to].track->id});
  return out;
}

std::vector<uint64_t> conditionalSendsKey(const Project& p) {
  const Plan pl = plan(p, nullptr, nullptr);
  std::vector<uint64_t> key;
  for (const SendLink& l : pl.sends)
    if (l.conditional)
      key.push_back((static_cast<uint64_t>(pl.nodes[l.from].track->id.value) << 33) ^
                    (static_cast<uint64_t>(pl.nodes[l.to].track->id.value) << 1) ^ (l.delayed ? 1u : 0u));
  for (const Wire& w : wiresOf(p)) {  // BR22.M: a cable into an Audio In that is heard (Plan::hearsAudioIn)
    if (!w.toRecordInput()) continue;
    const Track* t = findTrackPtr(p, w.recordInput);
    if (t != nullptr && t->mixer.monitor == MonitorMode::In) key.push_back((uint64_t{1} << 63) | t->id.value);
    else if (t != nullptr && fromMaster(p, w) && resamplesNow(*t, true)) key.push_back((uint64_t{3} << 62) | t->id.value);  // BR22.Q
  }
  return key;
}

}  // namespace pq::doc
