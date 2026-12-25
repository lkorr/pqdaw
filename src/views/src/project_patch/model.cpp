// The project patch model (T4.13): the lowered ProjectGraph read back onto the document, and its automatic layout.
// See pq/views/project_patch/project_patch.h.

#include "pq/views/project_patch/project_patch.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "builder.h"

namespace pq::views::project_patch {

int32_t Node::input(std::string_view name) const noexcept {
  for (size_t i = 0; i < inputs.size(); ++i)
    if (inputs[i].name == name) return static_cast<int32_t>(i);
  return -1;
}

int32_t Node::output(std::string_view name) const noexcept {
  for (size_t i = 0; i < outputs.size(); ++i)
    if (outputs[i].name == name) return static_cast<int32_t>(i);
  return -1;
}

uint32_t ProjectPatch::bandOf(doc::TrackId t) const noexcept {
  for (uint32_t i = 0; i < bands.size(); ++i)
    if (bands[i].track == t) return i;
  return kNone;
}

uint32_t ProjectPatch::nodeOf(doc::DeviceId d) const noexcept {
  for (uint32_t i = 0; i < nodes.size(); ++i)
    if (nodes[i].kind == NodeKind::Device && nodes[i].device == d) return i;
  for (uint32_t i = 0; i < nodes.size(); ++i)  // T4.8: inside a rack; TX.groups: inside a closed group
    if (!nodes[i].inner.empty() && std::find(nodes[i].inner.begin(), nodes[i].inner.end(), d) != nodes[i].inner.end()) return i;
  return kNone;
}

namespace {

// BR.K: the groups' dead-end ports (Port::deadEnd), from the document's wires: one pass over them and the devices,
// made once per document (DocDerived::deadEnds: a re-layout reuses it; SW-A-31: no device search per wire), then one
// over the nodes.
void markDeadEnds(ProjectPatch& pp, const doc::Project& project, DocDerived& derived) {
  using Flags = DocDerived::DeadEndFlags;
  if (!derived.deadEnds) {
    auto& map = derived.deadEnds.emplace();
    std::unordered_set<uint32_t> groups, notes;
    doc::forEachTrack(project, [&](const doc::Track& t, const doc::Track*) {
      for (const doc::DevicePtr& d : t.devices) {
        if (doc::isGroupDevice(*d)) groups.insert(d->id.value);
        else if (doc::isNoteDevice(*d)) notes.insert(d->id.value);
      }
    });
    auto flags = [&](doc::DeviceId d) -> Flags* { return groups.count(d.value) != 0 ? &map[d.value] : nullptr; };
    for (const doc::Wire& w : doc::wiresOf(project)) {
      const bool fromDevice = !w.fromNoteSource() && !w.fromMixerOut();
      if (fromDevice)
        if (Flags* f = flags(w.from)) {
          if (w.port == doc::kGroupInPort) f->inRead = true;
          else if (w.port.empty()) f->outRead = true;
        }
      if (w.toMixer() || w.toRecordInput()) continue;
      Flags* f = flags(w.to);
      if (f == nullptr) continue;
      if (w.param == doc::kGroupOutPort) f->outFed = true;
      if (!w.param.empty()) continue;
      // Audio into its main input: not the notes (a track's note source, a note device's notes).
      if (w.fromNoteSource() || (fromDevice && notes.count(w.from.value) != 0)) continue;
      f->audioIn = true;
    }
  }
  const auto& map = *derived.deadEnds;
  if (map.empty()) return;
  for (Node& n : pp.nodes) {
    if (!((n.group && n.kind == NodeKind::Device) || n.kind == NodeKind::Terminal)) continue;
    const auto it = map.find(n.device.value);
    if (it == map.end()) continue;
    const Flags& f = it->second;
    const bool in = f.audioIn && !f.inRead, out = f.outFed && !f.outRead;
    if (n.kind == NodeKind::Terminal) {
      // MX.11: a circuit area's sockets are its left-out members' ports, and its Out is a closed block's (no mark)
      if (n.capsule < pp.nodes.size() && pp.nodes[n.capsule].circuit) continue;
      if (!n.outputs.empty()) n.outputs[0].deadEnd = in;  // In: its port is the group's In
      if (!n.inputs.empty()) n.inputs[0].deadEnd = out;   // Out
      continue;
    }
    if (!n.inputs.empty()) n.inputs[0].deadEnd = in;
    if (!n.outputs.empty()) n.outputs[0].deadEnd = out && n.groupOpen;  // closed: an unwired output shows as one
  }
}

}  // namespace

// BR17.G: Node::latencyMs — what each block reports as latency (a lookahead, a Linear Imager EQ), a group the largest
// of its insides'. One pass over the devices for the few that report any, then their groups up; then one over the nodes.
void markLatencies(ProjectPatch& pp, const doc::Project& project, DocDerived& derived) {
  if (!derived.latencies) {
    auto& map = derived.latencies.emplace();
    std::unordered_map<uint32_t, const doc::Device*> byId;  // the blocks of `of`
    const doc::Track* of = nullptr;
    for (const doc::ReportedLatency& r : doc::reportedLatencies(project)) {  // (track by track)
      if (r.track != of) {
        of = r.track;
        byId.clear();
        for (const doc::DevicePtr& d : of->devices) byId.emplace(d->id.value, d.get());
      }
      const float ms = static_cast<float>(r.seconds * 1000.0);
      if (!(ms > 0.0f)) continue;
      for (const doc::Device* at = r.device; at != nullptr;) {
        float& v = map[at->id.value];
        v = std::max(v, ms);
        const auto it = byId.find(at->group.value);
        at = at->group.valid() && it != byId.end() ? it->second : nullptr;
      }
    }
  }
  const auto& map = *derived.latencies;
  if (map.empty()) return;
  for (Node& n : pp.nodes)
    if (n.kind == NodeKind::Device)
      if (const auto it = map.find(n.device.value); it != map.end()) n.latencyMs = it->second;
}

// VS.53: what a render replaces: by the frozen state, so it is the same whichever lowering the model was made with, one with the tracks
// live or the link's, which has these blocks no more. What only the live one says of such a cable (its one-sample delay, a note signal it
// does not carry, a loop that cannot run) goes with it: nothing runs there.
void markFrozen(ProjectPatch& pp, const doc::FrozenParts& frozen) {
  for (Node& n : pp.nodes) n.frozen = n.kind == NodeKind::Device && std::binary_search(frozen.blocks.begin(), frozen.blocks.end(), n.device);
  bool refused = false;
  for (Edge& e : pp.edges) {
    e.frozen = e.wire.valid() && std::binary_search(frozen.cables.begin(), frozen.cables.end(), e.wire);
    if (!e.frozen) continue;
    refused = refused || e.notesRefused;
    e.delayed = e.notesRefused = false;
    if (e.status == doc::WireStatus::Refused) e.status = doc::WireStatus::Inactive;
  }
  if (!refused) return;
  // An input's mark is that of the cables that end on it: those that are left give it again.
  for (Node& n : pp.nodes)
    for (Port& p : n.inputs) p.notesRefused = false;
  for (const Edge& e : pp.edges)
    if (e.notesRefused && e.hop + 1 == e.hops && e.toPort < pp.nodes[e.to].inputs.size()) pp.nodes[e.to].inputs[e.toPort].notesRefused = true;
}

// SV.2: ProjectPatch::chains and what each says (Node::chainGate …), from the racks the build found. Nothing without a rack.
void markChains(ProjectPatch& pp, const DocDerived& derived) {
  std::unordered_map<uint32_t, const doc::RackChain*> chains;  // with a chain mixer (parallel groups wired by hand have none)
  for (const auto& [id, t] : derived.tracks)
    for (const doc::RackInfo& r : t.racks)
      for (const doc::RackChain& c : r.chains)
        if (c.gateBlock.valid()) chains.emplace(c.id.value, &c);
  if (chains.empty()) return;
  for (uint32_t i = 0; i < pp.nodes.size(); ++i) {
    Node& n = pp.nodes[i];
    if (n.kind != NodeKind::Device || !n.group) continue;
    const auto it = chains.find(n.device.value);
    if (it == chains.end()) continue;
    n.chainGate = it->second->gateBlock, n.chainOn = it->second->active, n.chainSolo = it->second->solo;
    pp.chains.push_back(i);
  }
}

// ---- IS.3: the regions ------------------------------------------------------------------------------------------------

namespace {

void makeRegions(ProjectPatch& pp) {
  const size_t bands = pp.bands.size();
  pp.regions.reserve(bands);
  for (uint32_t b = 0; b < bands; ++b)
    pp.regions.push_back({b, kNone, pp.bands[b].parent < 0 ? kNone : static_cast<uint32_t>(pp.bands[b].parent), pp.bands[b].depth});
  for (uint32_t i = 0; i < pp.nodes.size(); ++i) {
    const Node& n = pp.nodes[i];
    if (!n.group || !n.groupOpen || n.band >= bands) continue;
    uint32_t parent = n.band, guard = 0;
    for (uint32_t c = n.capsule; c < pp.nodes.size() && guard < 32; c = pp.nodes[c].capsule, ++guard) {
      const auto it = std::lower_bound(pp.regions.begin() + static_cast<std::ptrdiff_t>(bands), pp.regions.end(), c,
                                       [](const Region& r, uint32_t node) { return r.node < node; });
      if (it == pp.regions.end() || it->node != c) continue;  // (a circuit area: no region)
      parent = static_cast<uint32_t>(it - pp.regions.begin());
      break;
    }
    pp.regions.push_back({n.band, i, parent, static_cast<uint16_t>(pp.regions[parent].depth + 1)});
  }
}

}  // namespace

LaneRect regionRect(const ProjectPatch& pp, const Region& r) noexcept {
  if (r.node < pp.nodes.size()) {
    const Node& n = pp.nodes[r.node];
    return {n.x, n.y, n.x + n.w, n.y + n.h};
  }
  if (r.band >= pp.bands.size()) return {};
  const Band& b = pp.bands[r.band];
  if (b.kind == doc::TrackKind::Group) return {b.cx0, b.cy0, b.cx1, b.cy1};
  return {b.x0, b.y, b.x1, b.y + b.h};
}

uint32_t regionAt(const ProjectPatch& pp, graph::Point2 w, uint32_t band, std::span<const uint32_t> skip) noexcept {
  for (size_t i = pp.regions.size(); i-- > pp.bands.size();) {  // (an inner one comes after an outer one)
    const Region& r = pp.regions[i];
    if (band != kNone && r.band != band) continue;
    const LaneRect f = regionRect(pp, r);
    if (!(w.x >= f.x0 && w.x <= f.x1 && w.y >= f.y0 && w.y <= f.y1)) continue;
    if (std::none_of(skip.begin(), skip.end(), [&](uint32_t s) { return s == r.node || insideNode(pp, r.node, s); })) return static_cast<uint32_t>(i);
  }
  return band < pp.bands.size() ? band : kNone;
}

// ---- the model -------------------------------------------------------------------------------------------------------

ProjectPatch buildProjectPatch(const doc::Project& project, const doc::LoweredProject& lowered,
                               const doc::DeviceLibrary* devices, const LayoutOptions& options) {
  const std::unique_ptr<Builder> builder = makeBuilder(project, lowered, devices, options);  // IS.1
  Builder& b = *builder;
  b.out.layout = options.layout;
  b.run();
  b.out.mixerScale = b.mixerScale();  // IS.4
  makeRegions(b.out);  // IS.3
  markDeadEnds(b.out, project, *b.derived);
  markLatencies(b.out, project, *b.derived);
  if (options.frozen != nullptr) markFrozen(b.out, *options.frozen);
  markChains(b.out, *b.derived);
  return std::move(b.out);
}

// ---- the check against the graph ------------------------------------------------------------------------------------

std::string checkAgainstGraph(const ProjectPatch& pp, const doc::Project& project, const doc::LoweredProject& low) {
  const graph::ProjectGraph& g = low.graph;
  // Bands ↔ graph tracks.
  std::vector<uint32_t> bandOfGraph(g.tracks.size(), kNone);
  for (uint32_t i = 0; i < pp.bands.size(); ++i) {
    const Band& b = pp.bands[i];
    if (b.graphTrack == kNone) continue;
    if (b.graphTrack >= g.tracks.size()) return "band " + b.name + ": graph track out of range";
    if (bandOfGraph[b.graphTrack] != kNone) return "graph track " + std::to_string(b.graphTrack) + " has two bands";
    bandOfGraph[b.graphTrack] = i;
    if (g.tracks[b.graphTrack].id != b.track.value) return "band " + b.name + ": not its graph track's id";
    if (g.tracks[b.graphTrack].role != b.role) return "band " + b.name + ": role differs";
  }
  for (uint32_t t = 0; t < ownTracksOf(low) && t < g.tracks.size(); ++t)
    if (bandOfGraph[t] == kNone && !pp.partial) return "graph track " + g.tracks[t].name + " has no band";  // (CV.2)
  // RT.2: a Resampling shadow (lower.h "Audio In") is drawn as the track it repeats (its band; no blocks of its own).
  for (auto t = static_cast<uint32_t>(ownTracksOf(low)); t < g.tracks.size(); ++t)
    for (uint32_t o = 0; o < ownTracksOf(low); ++o)
      if (low.trackIds[o] == low.trackIds[t]) bandOfGraph[t] = bandOfGraph[o];
  // Devices ↔ calls.
  for (uint32_t t = 0; t < ownTracksOf(low) && t < g.tracks.size(); ++t) {
    if (bandOfGraph[t] == kNone) continue;  // CV.2: a track left out
    const graph::Patch& tp = *g.tracks[t].patch;
    const Band& b = pp.bands[bandOfGraph[t]];
    // TX.groups: an opened group's members are blocks of the band too (inside its capsule).
    // GU.2: and a nested capsule's members (any depth).
    std::vector<uint32_t> blocks = b.devices;
    // MX.11: and the blocks a circuit area draws (any depth).
    for (size_t i = 0; i < blocks.size(); ++i) {
      const Node& d = pp.nodes[blocks[i]];
      if (d.group && d.groupOpen) blocks.insert(blocks.end(), d.members.begin(), d.members.end());
      else if (d.circuit) blocks.insert(blocks.end(), d.areaKids.begin(), d.areaKids.end());
    }
    uint32_t calls = 0;
    for (graph::NodeIndex n = 0; n < tp.nodeCount(); ++n) {
      const std::string& name = tp.nodeName(n);
      if (tp.node(n).kind != graph::NodeKind::Subcircuit || name.size() < 2 || name[0] != 'd' ||
          name.find_first_not_of("0123456789", 1) != std::string::npos)
        continue;
      ++calls;
      const doc::DeviceId id{static_cast<uint32_t>(std::stoul(name.substr(1)))};
      bool found = false;
      for (const uint32_t d : blocks) {
        const Node& nd = pp.nodes[d];
        // T4.8: inside a rack; TX.groups: inside a closed group
        if (!nd.inner.empty() && std::find(nd.inner.begin(), nd.inner.end(), id) != nd.inner.end()) {
          if (!nd.lowered) return "device " + name + " of " + b.name + ": inside a rack drawn as not lowered";
          if (tp.node(n).id.value != doc::nodeIdFor(doc::NodeRole::Device, id.value, 0))
            return "device " + name + " of " + b.name + ": its call is not the device's node";
          --calls;  // counted with its rack's block, not as a block of its own
          found = true;
          continue;
        }
        if (nd.device != id) continue;
        if (!nd.lowered || nd.call != tp.node(n).id) return "device " + name + " of " + b.name + ": not drawn as its call";
        found = true;
      }
      // BR22.B: an opened group's Mix block is its strip.
      if (!found)
        for (const Node& s : pp.nodes)
          if (s.kind == NodeKind::Strip && std::find(s.inner.begin(), s.inner.end(), id) != s.inner.end()) {
            --calls;
            found = true;
            break;
          }
      if (!found) return "device call " + name + " of " + b.name + " has no block";
    }
    uint32_t lowered = 0;
    for (const uint32_t d : blocks) lowered += pp.nodes[d].lowered ? 1u : 0u;
    if (lowered != calls) return "band " + b.name + ": " + std::to_string(lowered) + " lowered blocks, " + std::to_string(calls) + " calls";
  }
  for (const Band& b : pp.bands)
    if (b.graphTrack == kNone)
      for (const uint32_t d : b.devices)
        if (pp.nodes[d].lowered) return "band " + b.name + " is not lowered but has a lowered block";
  // BR.patch-io: a wire drawn as stretches between frame sockets (Edge::hops, consecutive) is checked as one edge from
  // its first stretch's source to its last stretch's target.
  std::vector<Edge> joined;
  joined.reserve(pp.edges.size());
  for (uint32_t k = 0; k < pp.edges.size(); ++k) {
    const Edge& e = pp.edges[k];
    if (e.hops <= 1) {
      joined.push_back(e);
      continue;
    }
    if (e.hop != 0 || k + e.hops > pp.edges.size()) return "edge " + std::to_string(k) + ": a stretch out of its wire's order";
    const Edge& last = pp.edges[k + e.hops - 1u];
    for (uint32_t i = 1; i < e.hops; ++i) {
      const Edge& x = pp.edges[k + i];
      const Edge& prev = pp.edges[k + i - 1];
      if (x.hop != i || x.hops != e.hops || x.wire != e.wire) return "edge " + std::to_string(k + i) + ": a stretch out of its wire's order";
      // Each stretch starts where the last one ended: at the same frame socket (a capsule's port and its terminal's).
      const Node& was = pp.nodes[prev.to];
      const Node& now = pp.nodes[x.from];
      const bool socket = (was.kind == NodeKind::Terminal && now.group && now.groupOpen && now.groupOut == prev.to &&
                           was.inputs[prev.toPort].name == now.outputs[x.fromPort].name) ||
                          (was.group && was.groupOpen && now.kind == NodeKind::Terminal && was.groupIn == x.from &&
                           was.inputs[prev.toPort].name == now.outputs[x.fromPort].name);
      if (!socket) return "edge " + std::to_string(k + i) + ": a stretch not continuing at its frame socket";
    }
    Edge w = e;
    w.to = last.to;
    w.toPort = last.toPort;
    joined.push_back(std::move(w));
    k += e.hops - 1u;
  }
  // Graph wires ↔ edges.
  std::vector<uint32_t> edgeOfWire(g.wires.size(), kNone);
  for (uint32_t k = 0; k < joined.size(); ++k) {
    const Edge& e = joined[k];
    if (e.graphWire == kNone) continue;
    if (e.graphWire >= g.wires.size()) return "edge " + std::to_string(k) + ": graph wire out of range";
    if (edgeOfWire[e.graphWire] != kNone) return "graph wire " + std::to_string(e.graphWire) + " drawn twice";
    edgeOfWire[e.graphWire] = k;
  }
  for (uint32_t w = 0; w < g.wires.size(); ++w) {
    const graph::ProjectWire& gw = g.wires[w];
    const std::string what = "graph wire " + g.tracks[gw.from.track].name + "." + gw.from.port + " → " +
                             g.tracks[gw.to.track].name + "." + gw.to.port;
    if (gw.to.track >= ownTracksOf(low)) continue;  // RT.2: what a Resampling shadow reads (its original's wires, again)
    if (bandOfGraph[gw.from.track] == kNone || bandOfGraph[gw.to.track] == kNone) {  // CV.2: to or from a track left out
      if (edgeOfWire[w] != kNone) return what + " is drawn, but one of its tracks is not";
      continue;
    }
    if (edgeOfWire[w] == kNone) return what + " is not drawn";
    const Edge& e = joined[edgeOfWire[w]];
    const Node& a = pp.nodes[e.from];
    const Node& b = pp.nodes[e.to];
    if (a.band != bandOfGraph[gw.from.track] || b.band != bandOfGraph[gw.to.track]) return what + ": drawn between other bands";
    if (b.kind == NodeKind::AudioIn) {  // RT.2: an Audio In cable: the audio route into the recording track's m<wire>
      if (gw.kind != graph::WireKind::Audio || gw.to.port != "m" + std::to_string(e.wire.value))
        return what + ": not the Audio In cable's route";
      continue;
    }
    if (gw.kind == graph::WireKind::Audio && gw.from.port == "out" && gw.to.port == "in") {
      if (e.kind != EdgeKind::Route || a.kind != NodeKind::Mixer || a.outputs[e.fromPort].name != "out" || b.kind != NodeKind::Sum)
        return what + ": not a route from the mixer into the Σ";
    } else if (gw.kind == graph::WireKind::Audio && (gw.from.port == "post" || gw.from.port == "pre")) {
      if (e.kind != EdgeKind::Send || a.kind != NodeKind::Mixer || b.kind != NodeKind::Sum ||
          a.outputs[e.fromPort].name != "s" + std::to_string(g.tracks[gw.to.track].id) || e.pre != (gw.from.port == "pre"))
        return what + ": not a send from the mixer's send pin into the return's Σ";
    } else if (gw.kind == graph::WireKind::Modulation || gw.kind == graph::WireKind::Sidechain) {
      if (e.kind != EdgeKind::Modulation || gw.from.port != "m" + std::to_string(e.wire.value) || gw.to.port != gw.from.port)
        return what + ": not the modulation edge of its wire";
    } else {
      return what + ": a kind the view does not draw";
    }
  }
  // Every other edge is internal to a band, or a same-track modulation wire into a driven param pin.
  for (const Edge& e : joined) {
    if (e.graphWire != kNone) continue;
    const Node& a = pp.nodes[e.from];
    const Node& b = pp.nodes[e.to];
    if (e.kind == EdgeKind::Route || e.kind == EdgeKind::Send) return "a route / send edge without a graph wire";
    const bool lowered = e.kind != EdgeKind::Modulation || e.status == doc::WireStatus::Lowered || e.status == doc::WireStatus::Delayed;
    if (!lowered) continue;  // an inactive / refused wire: drawn dim, not in the graph
    if (b.kind == NodeKind::AudioIn) continue;  // RT.2: a lowered one into a frozen recording track (no route) only
    if (a.band != b.band) return "an edge across bands without a graph wire";
    if (e.kind == EdgeKind::Modulation) {
      const Band& band = pp.bands[a.band];
      if (band.graphTrack == kNone) return "a lowered modulation wire on a band without a graph track";
      const graph::Patch& tp = *g.tracks[band.graphTrack].patch;
      std::string pin = b.inputs[e.toPort].name;
      graph::NodeId callId = b.call;
      if (!b.inner.empty()) {  // T4.8: "<param>@<device>" is that device's call inside the rack (no "@": the rack's own macro)
        const size_t at = pin.rfind('@');
        if (at == std::string::npos) continue;  // a macro: the rack's own param, read by its mappings
        callId = graph::NodeId{doc::nodeIdFor(doc::NodeRole::Device, static_cast<uint32_t>(std::stoul(pin.substr(at + 1))), 0)};
        pin.resize(at);
      }
      const auto call = tp.indexOf(callId);
      if (!call) return "a modulation wire into a block without a call";
      auto in = tp.findInput(*call, pin);
      if (!in) return "a modulation wire into a param the call does not have";
      // TX.patching: a param whose patch adds its wires after its own law takes them at `<param>_add`.
      if (tp.adjacency().driver[tp.flatInput(*call, *in)] == graph::kNone)
        if (const auto units = tp.findInput(*call, pin + "_add")) in = units;
      if (tp.adjacency().driver[tp.flatInput(*call, *in)] == graph::kNone)
        return "a modulation wire into a param pin the track patch leaves unconnected";
    }
  }
  // TX.groups: an opened group's capsule holds its terminals and members.
  for (const Node& c : pp.nodes) {
    if (!c.group || !c.groupOpen) continue;
    std::vector<uint32_t> kids = c.members;
    kids.push_back(c.groupIn);
    kids.push_back(c.groupOut);
    for (const uint32_t k : kids) {
      if (k == kNone || k >= pp.nodes.size()) return "group " + c.title + ": a terminal or member is missing";
      const Node& n = pp.nodes[k];
      if (n.capsule == kNone || &pp.nodes[n.capsule] != &c) return "group " + c.title + ": " + n.title + " is not its member";
      if (n.x < c.x || n.y < c.y || n.x + n.w > c.x + c.w + 0.01f || n.y + n.h > c.y + c.h + 0.01f)
        return "group " + c.title + ": " + n.title + " outside its capsule";
    }
  }
  // Groups contain their members.
  for (uint32_t i = 0; i < pp.bands.size(); ++i) {
    const Band& b = pp.bands[i];
    if (b.parent < 0) continue;
    const Band& gp = pp.bands[static_cast<size_t>(b.parent)];
    if (gp.kind != doc::TrackKind::Group) return "band " + b.name + ": parent is not a group";
    const doc::Track* gt = doc::findTrackPtr(project, gp.track);
    if (gt == nullptr || std::none_of(gt->children.begin(), gt->children.end(), [&](const doc::TrackPtr& c) { return c->id == b.track; }))
      return "band " + b.name + ": not a member of " + gp.name;
    if (b.x0 < gp.cx0 || b.x1 > gp.cx1 || b.y < gp.cy0 || b.y + b.h > gp.cy1) return "band " + b.name + ": outside its group's container";
  }
  return {};
}

}  // namespace pq::views::project_patch
