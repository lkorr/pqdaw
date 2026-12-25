#pragma once

// IS.1: what the project patch model is built with (project_patch.h, model.cpp): the tables of the document that a view keeps
// from build to build (DocDerived) and the Builder: bands, nodes, edges and groups' insides, the same in every layout of the
// circuit. Where they stand is a class of its own per layout, on top of Builder ("a LAYOUT" below): arrange_strips.cpp.
// For model.cpp, layouts.cpp and the arrange_*.cpp only.

#include <algorithm>
#include <charconv>
#include <optional>
#include <cmath>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "pq/document/audio_in.h"
#include "pq/document/instrument_groups.h"
#include "pq/document/item_strip.h"
#include "pq/document/main_path.h"
#include "pq/document/meta.h"
#include "pq/document/modules_eq.h"
#include "pq/document/modules_math.h"
#include "pq/meta/imager.h"
#include "pq/document/note_devices.h"
#include "pq/document/plugin_devices.h"
#include "pq/document/racks.h"
#include "pq/graph/layout.h"
#include "pq/graph/patch_file.h"
#include "pq/meta/registry.h"
#include "pq/views/circuit/circuit_scene.h"
#include "pq/views/meta/meta_face.h"
#include "pq/views/mixer/audio_from.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/project_patch/project_patch.h"
#include "track_face.h"

namespace pq::views::project_patch {

namespace m = metrics;

// RT.2: the graph tracks that are the plan's own (past them: Resampling shadows; a hand-built lowering has none).
inline size_t ownTracksOf(const pq::doc::LoweredProject& low) noexcept {
  return low.ownTracks != 0 ? low.ownTracks : low.graph.tracks.size();
}

inline float roundUp4(float v) noexcept { return std::ceil(v / 4.0f) * 4.0f; }
inline float textW(std::string_view s) noexcept { return 6.0f * static_cast<float>(s.size()); }  // ≈ the 11-px UI font

// The y offset of a node's pin: the main one (index 0) at the spine, the rest below it.
inline float pinY(const Node& n, size_t i) noexcept { return pinOffset(n, i); }
// Where the spine (pin 0) sits from the node's top.
inline float spineOf(const Node& n) noexcept { return pinY(n, 0); }
// TX.mod-all: the pin rows a block needs (anchored params have none) and the height they take.
inline size_t pinRows(const Node& n) noexcept {
  size_t in = 0, out = 0;
  for (const Port& q : n.inputs) in += q.anchored || q.jack ? 0 : 1;  // MX.4: nor jacks (on the panel)
  for (const Port& q : n.outputs) out += q.jack ? 0 : 1;
  return std::max<size_t>({in, out, 1});
}
inline float rowsHeight(const Node& n) noexcept {
  return std::max(48.0f, metrics::kPinTop + metrics::kPinPitch * static_cast<float>(pinRows(n) - 1) + 16.0f);
}

inline std::string sendLetter(size_t returnIndex) {
  std::string s;
  size_t i = returnIndex;
  do {
    s.insert(s.begin(), static_cast<char>('A' + i % 26));
    i = i / 26;
  } while (i-- > 0);
  return s;
}

// PF.2: what a build derives from the document alone (no layout options): the wires by track and, per track, its main
// path, stages and racks. Valid while the snapshot it was made from is (ModelCache keeps it with its snapshot and
// lowering; pointers into the document).
struct DocDerived {
  bool indexed = false;
  std::unordered_map<uint32_t, uint32_t> graphIndex;
  std::unordered_map<uint32_t, size_t> returnIndex;
  std::unordered_map<uint32_t, std::vector<std::string>> modulatedParams;
  std::unordered_map<uint32_t, doc::WireState> wireStatus;  // (BR20.A: with its reason)
  std::unordered_map<uint32_t, uint32_t> modGraphWire;
  std::unordered_map<uint32_t, const doc::Track*> trackById;
  std::unordered_map<const graph::Patch*, std::unordered_set<std::string_view>> paramsOf;  // (patches of the lowering)
  // The project's wires by track (each wire under the track of its source device and of its target device, once per
  // track, in wiresOf order): a group's wires are among its track's, so the per-group passes read ~one track's wires
  // instead of the whole project's.
  std::unordered_map<uint32_t, std::vector<const doc::Wire*>> trackWires;
  std::unordered_map<uint32_t, uint32_t> groupOf;  // a grouped device's group (device ids)
  // Pointer tables beside trackWires (not carried): the devices by id and the groups' Mix blocks; each group's own contents
  // in list order (doc::groupMembers); and, a track at a time, the wires that touch a group or a device inside it at any
  // depth, in trackWires' order (Builder::wiresTouching).
  std::optional<doc::GroupMixIndex> devices;
  std::unordered_map<uint32_t, std::vector<const doc::Device*>> inside;
  std::unordered_map<uint32_t, std::vector<const doc::Wire*>> touching;
  std::unordered_set<uint32_t> touched;  // the tracks `touching` has
  // SW.P3: doc::groupMembers of each group the build drew (by group id; pointers into this snapshot: not carried).
  std::unordered_map<uint32_t, std::vector<const doc::Device*>> members;
  // SW.P3: panelBlock's fold layout and outline of each block drawn as a panel (by device id), for the panel object and
  // the view state's folds they were made for (a fold toggled: made again). The outline made its bottom element.
  struct PanelGeo {
    const doc::Panel* panel = nullptr;
    // BR21.B: a closed group's face panel (its panel with the strip), kept while its source panel and Mix block stay
    doc::PanelPtr faceOf;  // (held: no address reused by another panel)
    doc::DeviceId faceMix;
    doc::StripPreset facePreset = doc::StripPreset::None;  // PS.1
    std::shared_ptr<const doc::Panel> face;
    std::vector<std::pair<uint32_t, bool>> folds;
    doc::FoldLayout layout;
    std::optional<FaceShape> shape;
  };
  std::unordered_map<uint32_t, PanelGeo> panelGeo;
  // SW.P3: each group's wires among its contents (Builder::wiresWithin), by group id.
  std::unordered_map<uint32_t, std::vector<const doc::Wire*>> wiresWithin;
  size_t nodesHint = 0, edgesHint = 0;  // SW.P3: the last build's counts (reserved: a Node is large to move)
  struct PerTrack {
    bool made = false;
    const doc::Track* of = nullptr;        // the track it was made from (SW-A-04: kept while the snapshot shares it)
    doc::MainPath path;                    // TX.all-free: its main path (doc::mainPath)
    std::vector<doc::ChainStage> stages;   // TMM.10-fix1: doc::trackStages (empty without a meta block or group)
    std::vector<doc::RackInfo> racks;      // GU.9: doc::findRacks
    std::vector<const doc::Device*> top;   // doc::topLevelBlocks
  };
  std::unordered_map<uint32_t, PerTrack> tracks;
  // A closed group's block: what is inside it at any depth, the ports its wires cross its edge by (as first added to
  // the block), the control its main input is added to (addedControl).
  struct Closed {
    bool made = false, addedMade = false;
    std::vector<doc::DeviceId> inner;
    std::vector<Port> ins, outs;
    std::string added;
  };
  std::unordered_map<uint32_t, Closed> closed;
  // BR.K: what the document's wires say of each device's group ports (markDeadEnds), keyed by device id; made once.
  struct DeadEndFlags {
    bool audioIn = false, inRead = false, outFed = false, outRead = false;
  };
  std::optional<std::unordered_map<uint32_t, DeadEndFlags>> deadEnds;
  // BR17.G: each device that reports latency (doc::reportedLatencySeconds: its lookaheads, a Linear Imager EQ) and every
  // group around it, by device id, in ms (markLatencies); made once.
  std::optional<std::unordered_map<uint32_t, float>> latencies;
  bool structureKept = false;  // SW-A-04 (carryDerived): only the pointer tables are made by prepare
  std::optional<doc::MainLinks> mainLinks;      // made once (one pass over the wires)
  std::optional<doc::AudioInCables> audioIns;  // made once, at the first audio track's lane (the same)
  std::optional<doc::VoiceContexts> contexts;  // GU.2: made at the first group off its track's path (an instrument group?)
};

struct Builder {
  struct Piece {  // crossingEdges: one stretch of a wire between frames' sockets
    uint32_t from;
    int32_t fromPort;
    uint32_t to;
    int32_t toPort;
  };
  std::vector<uint32_t> crossUp, crossDown;
  std::vector<Piece> crossPieces;
  Builder(const doc::Project& project, const doc::LoweredProject& lowered, const doc::DeviceLibrary* lib,
          const LayoutOptions& options)
      : p(project), low(lowered), devices(lib), opt(options), derived(pickDerived(options, project)), graphIndex(derived->graphIndex),
        returnIndex(derived->returnIndex), modulatedParams(derived->modulatedParams), wireStatus(derived->wireStatus),
        modGraphWire(derived->modGraphWire), trackById(derived->trackById), paramsOf(derived->paramsOf) {}
  // PF.2: the document-derived tables of the last build when the snapshot and the lowering are the same ones; the
  // cache keeps this build's for the next.
  static std::shared_ptr<DocDerived> pickDerived(const LayoutOptions& o, const doc::Project& p) {
    ModelCache* mc = o.layoutCache;
    std::shared_ptr<DocDerived> d;
    if (mc != nullptr && o.snapshot && o.lowering && mc->snapshot == o.snapshot && mc->lowering == o.lowering && mc->derived)
      d = std::static_pointer_cast<DocDerived>(mc->derived);
    else if (mc != nullptr && o.metaOnly && o.snapshot && o.lowering && mc->snapshot && mc->lowering == o.lowering && mc->derived)
      d = carryDerived(*std::static_pointer_cast<DocDerived>(mc->derived), p);  // (the last snapshot is alive till below)
    else
      d = std::make_shared<DocDerived>();
    if (mc != nullptr) {
      mc->snapshot = o.snapshot;
      mc->lowering = o.lowering;
      mc->derived = o.snapshot && o.lowering ? d : nullptr;
    }
    return d;
  }

  // SW-A-04: the tables of `last` that only the document's structure and the lowering decide, for a snapshot `p` that
  // differs from last's by Meta edits alone; the pointer tables are made again (prepare), and a track's path, stages and
  // racks are kept where `p` holds the very track object they were made from (unchanged: its devices are the same
  // objects). The caller keeps last's snapshot alive meanwhile, so a kept pointer can't be a new object's address.
  static std::shared_ptr<DocDerived> carryDerived(DocDerived& last, const doc::Project& p) {
    auto d = std::make_shared<DocDerived>();
    if (!last.indexed) return d;
    d->graphIndex = std::move(last.graphIndex);
    d->returnIndex = std::move(last.returnIndex);
    d->modulatedParams = std::move(last.modulatedParams);
    d->wireStatus = std::move(last.wireStatus);
    d->modGraphWire = std::move(last.modGraphWire);
    d->paramsOf = std::move(last.paramsOf);
    d->groupOf = std::move(last.groupOf);
    d->closed = std::move(last.closed);
    d->deadEnds = std::move(last.deadEnds);
    d->structureKept = true;
    doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track*) {
      const auto it = last.tracks.find(t.id.value);
      if (it != last.tracks.end() && it->second.made && it->second.of == &t) d->tracks.emplace(t.id.value, std::move(it->second));
    });
    return d;
  }

  const doc::Project& p;
  const doc::LoweredProject& low;
  const doc::DeviceLibrary* devices;
  const LayoutOptions& opt;
  ProjectPatch out;
  // PF.2: what the build derives from the document (and its lowering) alone, shared with the view's ModelCache while
  // the snapshot and the lowering stay the same (a re-layout: a resize, a nudge, a fold). The tables below are its.
  std::shared_ptr<DocDerived> derived;
  std::unordered_map<uint32_t, uint32_t>& graphIndex;   // track id → graph track
  std::unordered_map<uint32_t, size_t>& returnIndex;    // return track id → its index among the returns
  std::unordered_map<uint32_t, std::vector<std::string>>& modulatedParams;  // device id → params wires drive
  std::unordered_map<uint32_t, doc::WireState>& wireStatus;
  std::unordered_map<uint32_t, uint32_t>& modGraphWire;  // doc wire id → graph wire index (cross-track)
  std::unordered_map<uint32_t, const doc::Track*>& trackById;
  std::unordered_map<const graph::Patch*, std::unordered_set<std::string_view>>& paramsOf;
  // TMM.10-fix1: the band's stages (doc::trackStages): which meta device the note source reaches.
  const std::vector<doc::ChainStage>* bandStages = nullptr;
  // GU.9 (racks.h): a rack's chains off the path (node → the path chain it stacks under, in chain order) — drawn as
  // parallel group capsules under the chain on the path, the shared feed and sum their wires.
  std::unordered_map<uint32_t, uint32_t> stackUnder;
  std::vector<uint32_t> stackOrder;  // those nodes, each after the one it stacks under
  // TX.groups: each opened group's contents, placed relative to its capsule's top-left (layout() adds the capsule's
  // place, then the nudges).
  struct Capsule {
    uint32_t node = kNone;
    std::vector<std::pair<uint32_t, graph::Point2>> rel;
  };
  std::vector<Capsule> capsules;
  // MX.11 (project_patch.h Node "CIRCUIT AREAS"): each closed group drawn with a circuit area — its node, the area's rect
  // on its panel (panel units), its kids at their places in the group (its own units, as a capsule's members') and the
  // box they span there; placed in the area once the group has its place (layout(): placeAreas). Outer areas before the
  // areas of their kids (an entry is made before its kids are built).
  struct Area {
    uint32_t node = kNone;
    float rx = 0, ry = 0, rw = 0, rh = 0;
    std::vector<std::pair<uint32_t, graph::Point2>> rel;
  };
  std::vector<Area> areas;
  uint32_t rootNode = kNone;  // MX.18: LayoutOptions::root's node (placeAreas), kNone: none
  uint32_t inArea = 0;  // > 0: building an area's kids (a group there is drawn closed)
  // PF.2: whether device `d` is `g` or inside it at any depth (its group chain, as doc::groupContains, by hash).
  bool within(doc::DeviceId d, doc::DeviceId g) const {
    uint32_t x = d.value;
    for (uint32_t depth = 0; depth <= doc::kMaxGroupDepth; ++depth) {
      if (x == g.value) return true;
      const auto it = derived->groupOf.find(x);
      if (it == derived->groupOf.end()) return false;
      x = it->second;
    }
    return false;
  }
  // SW.P2: the member of group `g` that is or holds `d` (any depth; invalid: `d` is not inside `g`) — one walk up `d`'s
  // groups where a box lookup asked within() of every member (a group's wires × its members × the depth, every build).
  doc::DeviceId childOf(doc::DeviceId d, doc::DeviceId g) const {
    uint32_t x = d.value;
    for (uint32_t depth = 0; depth <= doc::kMaxGroupDepth; ++depth) {
      const auto it = derived->groupOf.find(x);
      if (it == derived->groupOf.end()) return {};
      if (it->second == g.value) return doc::DeviceId{x};
      x = it->second;
    }
    return {};
  }
  const std::vector<const doc::Wire*>& wiresOn(const doc::Track& t) const {
    static const std::vector<const doc::Wire*> none;
    const auto it = derived->trackWires.find(t.id.value);
    return it == derived->trackWires.end() ? none : it->second;
  }
  // SW.P3: track `t`'s wires (wiresOn order) whose both ends are group `g` or a device inside it, any depth — what the
  // per-group passes (circuitLayout, a miniature) look at, of a whole track's wires, made once per snapshot. Any other
  // wire has an end outside `g`: their kidOf answers −1 for it.
  const std::vector<const doc::Wire*>& wiresWithin(doc::DeviceId g, const doc::Track& t) {
    const auto [it, made] = derived->wiresWithin.try_emplace(g.value);
    if (made) {
      auto in = [&](doc::DeviceId d) { return d == g || (d.valid() && childOf(d, g).valid()); };
      for (const doc::Wire* wp : wiresTouching(g, t))
        if (!wp->fromNoteSource() && in(wp->from) && in(wp->to)) it->second.push_back(wp);
    }
    return it->second;
  }
  // Of track `t`'s wires (wiresOn order) those with an end on group `g` or on a device inside it, any depth. Made for all
  // of the track's groups at once: each wire goes to the groups round its two ends (each group looked through all of the
  // track's wires: groups x wires).
  const std::vector<const doc::Wire*>& wiresTouching(doc::DeviceId g, const doc::Track& t) const {
    static const std::vector<const doc::Wire*> none;
    if (derived->touched.insert(t.id.value).second)
      for (const doc::Wire* wp : wiresOn(t)) {
        auto round = [&](doc::DeviceId d) {
          if (!d.valid()) return;
          uint32_t x = d.value;
          for (uint32_t depth = 0; depth <= doc::kMaxGroupDepth; ++depth) {
            if (const doc::Device* at = deviceOf(doc::DeviceId{x}); at != nullptr && doc::isGroupDevice(*at)) {
              std::vector<const doc::Wire*>& v = derived->touching[x];
              if (v.empty() || v.back() != wp) v.push_back(wp);  // (the other end had it)
            }
            const auto up = derived->groupOf.find(x);
            if (up == derived->groupOf.end()) return;
            x = up->second;
          }
        };
        if (!wp->fromNoteSource()) round(wp->from);
        if (!wp->toMixer()) round(wp->to);
      }
    const auto it = derived->touching.find(g.value);
    return it == derived->touching.end() ? none : it->second;
  }
  const doc::Device* deviceOf(doc::DeviceId d) const noexcept { return derived->devices->find(d).device; }
  // doc::groupMembersDeep, as ids (list order), without reading the list.
  std::vector<doc::DeviceId> insideOf(doc::DeviceId g) const {
    std::vector<std::pair<uint32_t, doc::DeviceId>> in;  // place in the list, device
    auto add = [&](auto&& self, doc::DeviceId group, uint32_t depth) -> void {
      const auto it = derived->inside.find(group.value);
      if (it == derived->inside.end() || depth > doc::kMaxGroupDepth) return;
      for (const doc::Device* d : it->second) {
        in.emplace_back(derived->devices->find(d->id).place, d->id);
        if (doc::isGroupDevice(*d)) self(self, d->id, depth + 1);
      }
    };
    add(add, g, 0);
    std::sort(in.begin(), in.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<doc::DeviceId> ids;
    ids.reserve(in.size());
    for (const auto& [place, d] : in) ids.push_back(d);
    return ids;
  }
  bool closedGroup(doc::DeviceId g) const noexcept {
    // BR.H: a group panel (scope) shows the groups inside its group as the circuit does (closed ones closed): one place
    // per block, the same sizes round it in every view (the scope group and those holding it stay opened).
    if (opt.scope.valid() && within(opt.scope, g)) return false;
    return std::find(opt.closedGroups.begin(), opt.closedGroups.end(), g) != opt.closedGroups.end();
  }
  // What is remembered of a track or block (IS.3: the one way to it here; the view's: saved_places.h), null: nothing.
  const doc::PatchNudge* nudgeEntry(uint32_t id) const noexcept {
    if (opt.nudges == nullptr) return nullptr;
    const auto it = opt.nudges->find(id);
    return it == opt.nudges->end() ? nullptr : &it->second;
  }
  // BR.H: block `d`'s stored place in group `g` (its own units, from the capsule's top-left), if it has one there.
  std::optional<graph::Point2> placeIn(doc::DeviceId d, doc::DeviceId g) const noexcept {
    const doc::PatchNudge* n = nudgeEntry(d.value);
    if (n == nullptr || n->placeIn != g.value || !std::isfinite(n->dx) || !std::isfinite(n->dy)) return std::nullopt;
    return graph::Point2{n->dx, n->dy};
  }
  void reportPlace(doc::DeviceId d, doc::DeviceId g, graph::Point2 at) const {
    if (opt.layoutCache != nullptr) opt.layoutCache->placed.push_back({d.value, g.value, at.x, at.y});
  }

  const graph::PatchLibrary* library() const noexcept { return low.graph.library; }

  void prepare() {
    if (derived->indexed) return;  // PF.2: the same snapshot and lowering as the last build
    derived->indexed = true;
    doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track*) { trackById.emplace(t.id.value, &t); });
    const bool kept = derived->structureKept;  // SW-A-04: the tables below but the pointer ones are the last build's
    if (!kept) {
      for (size_t i = 0; i < low.trackIds.size() && i < ownTracksOf(low); ++i)  // (RT.2: not a shadow)
        graphIndex[low.trackIds[i].value] = static_cast<uint32_t>(i);
      for (size_t i = 0; i < p.returns.size(); ++i) returnIndex[p.returns[i]->id.value] = i;
      for (const doc::WireState& s : low.wires) wireStatus[s.id.value] = s;
    }
    {
      auto& trackWires = derived->trackWires;
      derived->devices.emplace(p);
      for (const auto& [id, t] : trackById)
        for (const doc::DevicePtr& d : t->devices) {
          if (!d->group.valid()) continue;
          derived->inside[d->group.value].push_back(d.get());
          if (!kept) derived->groupOf.emplace(d->id.value, d->group.value);
        }
      auto find = [&](doc::DeviceId d) -> uint32_t {
        const doc::Track* t = d.valid() ? derived->devices->find(d).track : nullptr;
        return t == nullptr ? 0xFFFFFFFFu : t->id.value;
      };
      for (const doc::Wire& w : doc::wiresOf(p)) {
        const uint32_t a = w.fromNoteSource() ? 0xFFFFFFFFu : find(w.from), b = find(w.to);
        if (a != 0xFFFFFFFFu) trackWires[a].push_back(&w);
        if (b != 0xFFFFFFFFu && b != a) trackWires[b].push_back(&w);
      }
    }
    if (kept) return;
    for (const doc::Wire& w : doc::wiresOf(p)) {
      if (statusOf(w.id) == doc::WireStatus::Invalid) continue;
      if (w.toMixer() || w.param.empty()) continue;  // TX.all-free: a main input (kMainPort) or a mixer: no param pin
      auto& v = modulatedParams[w.to.value];
      if (std::find(v.begin(), v.end(), w.param) == v.end()) v.push_back(w.param);
    }
    for (size_t gi = 0; gi < low.graph.wires.size(); ++gi) {
      const graph::ProjectWire& gw = low.graph.wires[gi];
      // (DY.2: a sidechain — a cable into another track's signal input — is the same document wire's port m<wire>)
      if ((gw.kind == graph::WireKind::Modulation || gw.kind == graph::WireKind::Sidechain) && gw.from.port.size() > 1 &&
          gw.from.port[0] == 'm')
        modGraphWire[static_cast<uint32_t>(std::stoul(gw.from.port.substr(1)))] = static_cast<uint32_t>(gi);
      // RT.2 (lower.h "Audio In"): an Audio In cable is an audio route into the recording track's `in m<wire>` — from
      // the source's m<wire>, a mixer's `post`, or (Resampling) the master's shadow's `out`: keyed by its target port.
      else if (gw.kind == graph::WireKind::Audio && gw.to.track < ownTracksOf(low) && gw.to.port.size() > 1 &&
               gw.to.port[0] == 'm' && gw.to.port.find_first_not_of("0123456789", 1) == std::string::npos)
        modGraphWire[static_cast<uint32_t>(std::stoul(gw.to.port.substr(1)))] = static_cast<uint32_t>(gi);
    }
  }

  doc::WireStatus statusOf(doc::WireId id) const {
    const auto it = wireStatus.find(id.value);
    return it == wireStatus.end() ? doc::WireStatus::Inactive : it->second.status;
  }
  // BR20.A: a cable from an instrument's In that carries no note signal (doc::WireRefusal::Notes).
  bool notesRefused(doc::WireId id) const {
    const auto it = wireStatus.find(id.value);
    return it != wireStatus.end() && it->second.reason == doc::WireRefusal::Notes;
  }

  // T4.8: the port of `node` a wire end on `device`.`port` uses: the port itself, or on a rack's block for a device
  // inside it "<port>@<device id>".
  static std::string portKey(const Node& node, doc::DeviceId device, const std::string& port) {
    return node.device == device ? port : port + "@" + std::to_string(device.value);
  }
  // SW.P3: the index of the port among `ports` that portKey(node, device, port) names (−1: none), without making the
  // key (graphEdges looks up both ends of every wire, and each crossing of a frame: thousands of strings per build).
  static int32_t keyedPort(const std::vector<Port>& ports, const Node& node, doc::DeviceId device, std::string_view port) noexcept {
    if (node.device == device) {
      for (size_t i = 0; i < ports.size(); ++i)
        if (ports[i].name == port) return static_cast<int32_t>(i);
      return -1;
    }
    char buf[16];
    const auto r = std::to_chars(buf, buf + sizeof buf, device.value);
    const std::string_view id(buf, static_cast<size_t>(r.ptr - buf));
    const size_t len = port.size() + 1 + id.size();
    for (size_t i = 0; i < ports.size(); ++i) {
      const std::string& n = ports[i].name;
      if (n.size() == len && n.compare(0, port.size(), port) == 0 && n[port.size()] == '@' && n.compare(port.size() + 1, id.size(), id) == 0)
        return static_cast<int32_t>(i);
    }
    return -1;
  }
  static int32_t keyedOutput(const Node& node, doc::DeviceId device, std::string_view port) noexcept {
    return keyedPort(node.outputs, node, device, port);
  }
  static int32_t keyedInput(const Node& node, doc::DeviceId device, std::string_view port) noexcept {
    return keyedPort(node.inputs, node, device, port);
  }

  // ---- nodes ----------------------------------------------------------------------------------------------------

  // TX.resize: a closed device block at its stored scale (ViewState::patchNudges' scale): its rect, its pins' rows
  // (pinOffset) and its controls' anchors all `scale` times their own (what is drawn on it follows: SceneNode::scale).
  // An opened device keeps its size (its frame holds the atoms at the canvas's zoom). TX.group-resize: an opened group's
  // stored scale scales its contents instead (scaleCapsule).
  // bug-spawn-resize: the scale is only noted here (Node::pendingScale) and applied once the block has its place
  // (applyScale: layout() for a band's blocks, groupNode after its circuit layout for a capsule's members): every place
  // is laid out at the blocks' own sizes, so resizing one moves no other block (its neighbours are pushed only where it
  // comes to overlap them; its band grows only where it reaches past its edge).
  Node scaled(Node n) const {
    if (n.expanded || (n.group && n.groupOpen)) return n;
    n.pendingScale = storedScale(n.device);
    return n;
  }
  // At once (a closed group's miniature: its boxes are its members at their sizes).
  Node scaledNow(Node n) const {
    if (n.expanded || (n.group && n.groupOpen)) return n;
    if (const float k = storedScale(n.device); k != 1.0f) scaleBy(n, k);
    return n;
  }
  static void applyScale(Node& n) {
    if (n.pendingScale == 1.0f) return;
    const float k = n.pendingScale;
    n.pendingScale = 1.0f;
    scaleBy(n, k);
  }
  // A device's stored scale (its nudge's; 1: none), clamped.
  float storedScale(doc::DeviceId d) const {
    const doc::PatchNudge* e = nudgeEntry(d.value);
    if (e == nullptr || e->scale == 1.0f || !std::isfinite(e->scale)) return 1.0f;
    return std::clamp(e->scale, doc::kMinPatchScale, doc::kMaxPatchScale);
  }
  // Node `n` `k` times its size, composed with its own scale: its rect, its pins' rows (pinOffset follows Node::scale;
  // an atom block's symbol rows and stubs here), its anchors.
  static void scaleBy(Node& n, float k) {
    n.scale *= k;
    n.w *= k;
    n.h *= k;
    for (Port& q : n.inputs)
      if (q.anchored) q.ax *= k, q.ay *= k, q.aclear *= k;
    for (std::vector<Port>* ports : {&n.inputs, &n.outputs})  // MX.4: its jacks
      for (Port& q : *ports)
        if (q.jack) q.jx *= k, q.jy *= k;
    if (n.symbol) {
      auto sp = std::make_shared<circuit::SymbolSpec>(*n.symbol);
      sp->w *= k;
      sp->h *= k;
      for (circuit::PinSpec& q : sp->inputs) q.y *= k, q.stub *= k;
      for (circuit::PinSpec& q : sp->outputs) q.y *= k, q.stub *= k;
      n.symbol = std::move(sp);
    }
  }
  // TX.group-resize (user 2026-11-09: "shrinking them will comparatively shrink everything else within it"): opened
  // capsule `node`'s contents `k` times their size and their distances from its top-left inside its title strip and
  // pad (its frame follows them; the strip and pad stay, as at any size): each member and terminal scaled (scaleBy,
  // composed with its own scale), a nested opened group's contents with it (any depth; an opened device keeps its size).
  // After circuitLayout, so the layouter (and its PF.2 cache) sees the contents at their own sizes.
  void scaleCapsule(uint32_t node, float k) {
    Capsule* cap = nullptr;
    for (Capsule& c : capsules)
      if (c.node == node) cap = &c;
    if (cap == nullptr || cap->rel.empty()) return;
    const float ox = m::kCapsulePad, oy = m::kCapsuleTitle + m::kCapsulePad;
    for (auto& [kid, r] : cap->rel) {
      r = {ox + (r.x - ox) * k, oy + (r.y - oy) * k};
      Node& kn = out.nodes[kid];
      kn.frameScale *= k;  // BR.H: its place is in its group's units
      if (kn.group && kn.groupOpen) scaleCapsule(kid, k);
      else if (!kn.expanded) scaleBy(kn, k);
    }
    Node& c = out.nodes[node];
    // BR.H: its slot and the frame's margins as the contents' (the pad and the title strip stay; the frame fits the
    // contents in layout()).
    c.w = roundUp4(std::max(ox + (c.w - ox) * k, 2.0f * m::kCapsulePad + 8.0f));
    c.h = roundUp4(std::max(oy + (c.h - oy) * k, oy + m::kCapsulePad + 8.0f));
    c.fitL = ox + (c.fitL - ox) * k, c.fitT = oy + (c.fitT - oy) * k;
    c.fitR = m::kCapsulePad + (c.fitR - m::kCapsulePad) * k, c.fitB = m::kCapsulePad + (c.fitB - m::kCapsulePad) * k;
    c.pinTop = oy + (c.pinTop - oy) * k;  // (its row's offset scaled as the contents')
  }

  uint32_t addNode(Node n) {
    out.nodes.push_back(std::move(n));
    return static_cast<uint32_t>(out.nodes.size() - 1);
  }

  void sizeBlock(Node& n, float minW) {
    float labelW = 0.0f;
    for (const Port& q : n.inputs) labelW = std::max(labelW, textW(q.label));
    float outW = 0.0f;
    for (const Port& q : n.outputs) outW = std::max(outW, textW(q.label));
    const size_t rows = std::max<size_t>({n.inputs.size(), n.outputs.size(), 1});
    n.w = roundUp4(std::max({minW, 32.0f + textW(n.title), 28.0f + labelW + outW}));
    n.h = roundUp4(std::max(48.0f, m::kPinTop + m::kPinPitch * static_cast<float>(rows - 1) + 16.0f));
  }

  // The device's call node in the track patch (kNone: not lowered).
  graph::NodeIndex callOf(const graph::Patch* tp, doc::DeviceId id) const {
    if (tp == nullptr) return graph::kNone;
    const auto idx = tp->findByName("d" + std::to_string(id.value));
    if (!idx || tp->node(*idx).kind != graph::NodeKind::Subcircuit) return graph::kNone;
    if (tp->node(*idx).id.value != doc::nodeIdFor(doc::NodeRole::Device, id.value, 0)) return graph::kNone;
    return *idx;
  }

  // GU.5b: an atom block drawn as the circuit editor's symbol of its atom (circuit::describe on the block's patch): its
  // size, and each of the block's ports at the pin of the atom port its terminal feeds (or is fed by).
  void atomSymbol(Node& n, const doc::Device& d) const {
    const graph::Patch* ap = doc::atomBlockPatch(doc::atomDeviceName(d));
    if (ap == nullptr) return;
    graph::NodeIndex atom = graph::kNone;
    for (graph::NodeIndex k = 0; k < ap->nodeCount(); ++k)
      if (ap->node(k).kind == graph::NodeKind::Atom) atom = k;
    if (atom == graph::kNone) return;
    const std::vector<uint8_t> wired(ap->node(atom).numInputs, 1);
    const circuit::SymbolSpec sp = circuit::describe(*ap, atom, wired);
    auto spec = std::make_shared<circuit::SymbolSpec>(sp);
    spec->inputs.clear();
    spec->outputs.clear();
    spec->caption.clear();
    auto pinOf = [&](std::string_view name, bool input) {
      circuit::PinSpec pin;
      pin.y = std::round(sp.h * 0.5f);
      pin.stub = 4.0f;
      for (const graph::Wire& w : ap->wires()) {
        const graph::NodeIndex term = input ? w.from.node : w.to.node;
        const graph::NodeKind want = input ? graph::NodeKind::Input : graph::NodeKind::Output;
        if ((input ? w.to.node : w.from.node) != atom || ap->node(term).kind != want || ap->nodeName(term) != name) continue;
        const std::vector<circuit::PinSpec>& pins = input ? sp.inputs : sp.outputs;
        const uint16_t port = input ? w.to.port : w.from.port;
        if (port < pins.size()) pin = pins[port];
      }
      pin.visible = true;
      return pin;
    };
    for (const Port& q : n.inputs) spec->inputs.push_back(pinOf(q.name, true));
    for (const Port& q : n.outputs) spec->outputs.push_back(pinOf(q.name, false));
    for (Port& q : n.inputs) q.label.clear();  // the symbol's own pin labels (an IC's) say it
    for (Port& q : n.outputs) q.label.clear();
    n.w = sp.w;
    n.h = sp.h;
    n.symbol = std::move(spec);
  }

  // GU.3 / AP.9: block `c` drawn AS panel `pnl` of device `id` (a closed group's, a device type's): at the panel's shown
  // size (SM.9: a fit panel's folded sections taken out, as the view state `opt.panelViews` has them; GU.5b: a round
  // panel's circle), taller when its pin rows need it; its pins on the edges. `list`: the devices an embedded panel
  // element looks its child up in (a group's track), null: none.
  void panelBlock(Node& c, const doc::Panel& pnl, doc::DeviceId id, const std::vector<doc::DevicePtr>* list) {
    c.groupPanel = true;
    const doc::PanelWindowView* pv = nullptr;
    if (opt.panelViews != nullptr)
      if (const auto it = opt.panelViews->find(id.value); it != opt.panelViews->end()) pv = &it->second;
    DocDerived::PanelGeo& geo = derived->panelGeo[id.value];
    static const std::vector<std::pair<uint32_t, bool>> kNoFolds;
    const std::vector<std::pair<uint32_t, bool>>& viewFolds = pv != nullptr ? pv->folds : kNoFolds;
    if (geo.panel != &pnl || geo.folds != viewFolds) {
      geo.panel = &pnl;
      geo.folds = viewFolds;
      geo.layout = panel::viewFoldLayout(pnl, pv, list);
      geo.shape = panel::panelShape(pnl, list, &geo.layout);
    }
    const doc::FoldLayout& folds = geo.layout;
    if (const std::optional<FaceShape>& ps = geo.shape; ps && ps->round) {
      c.panelRound = true;
      c.roundX = ps->centre.x;
      c.roundY = ps->centre.y;
      c.roundR = ps->radius;
      c.roundRY = ps->ry;
    }
    // BR22.H: a jack (panelJacks) goes with its element: what is folded above it moved it up (a pin of the closed
    // Auto Filter's Envelope section hung in the air under the panel).
    if (folds.folds)
      for (std::vector<Port>* ports : {&c.inputs, &c.outputs})
        for (Port& q : *ports)
          if (const int32_t e = q.jack ? pnl.indexOf(q.jackElement) : -1; e >= 0 && static_cast<size_t>(e) < folds.y.size())
            q.jy = folds.y[static_cast<size_t>(e)] + folds.h[static_cast<size_t>(e)] * 0.5f;
    if (folds.cut > 0.0f) {  // VS.45: … and with what it stands beside: a strip of items that does not show all of its columns
      const doc::ItemStrip strip = doc::itemStrip(pnl);
      for (std::vector<Port>* ports : {&c.inputs, &c.outputs})
        for (Port& q : *ports)
          if (const doc::PanelElement* e = q.jack ? pnl.find(q.jackElement) : nullptr; e != nullptr) {
            const doc::ItemStrip::Span at = strip.beside(e->x, e->w, strip.w - folds.cut);
            q.jx = at.x + at.w * 0.5f;
          }
    }
    const size_t rows = pinRows(c);
    c.w = roundUp4(std::max(folds.width, 24.0f));  // SM.11: a fit panel's shown width; VS.45: a strip of items'
    c.h = roundUp4(std::max(folds.height, m::kPinTop + m::kPinPitch * static_cast<float>(rows - 1) + 16.0f));
  }

  Node deviceNode(uint32_t band, const doc::Device& d, const graph::Patch* tp) {
    Node n;
    n.kind = NodeKind::Device;
    n.band = band;
    n.device = d.id;
    n.active = d.active;
    n.bypassable = !doc::isAtomDevice(d) && !doc::isValueDevice(d);  // BP.1
    n.instrument = d.kind == doc::DeviceKind::Instrument;
    // TMM.10-fix1: a chain meta device takes notes exactly when the note source reaches its chain input (its stage;
    // unplugged, or after another device, it does not, whatever its kind): the note wire is drawn to it, or not.
    if (doc::isMetaDevice(d))
      for (const doc::ChainStage& s : *bandStages)
        if (s.device == &d) n.instrument = s.in == doc::ChainSignal::Notes;
    {  // AR.1: the main signals it declares
      const doc::MainSignals ms = doc::declaredMainSignals(d);
      n.declNotesIn = ms.in == doc::ChainSignal::Notes;
      n.declNotesOut = ms.out == doc::ChainSignal::Notes;
    }
    if (doc::isNoteDevice(d)) {  // AP.2: a note stage (its signals: chainStages)
      n.noteStage = true;
      for (const doc::ChainStage& s : *bandStages)
        if (s.device == &d) n.notesOut = !s.offPath && s.out == doc::ChainSignal::Notes;
    }
    // The block's description (its name) from the library; its callee from what the graph calls, else the library.
    const doc::DeviceInfo* info = devices != nullptr ? devices->infoOf(d) : nullptr;
    // TX.node-menu: the device's own name when it has one (Ctrl+R; a node-menu atom block is named after its atom).
    n.title = !d.name.empty() ? d.name : info ? info->name : d.patch;
    const graph::NodeIndex call = callOf(tp, d.id);
    n.lowered = call != graph::kNone;
    if (n.lowered) n.call = tp->node(call).id;
    const graph::Patch* callee = nullptr;
    if (n.lowered && library() != nullptr) callee = library()->find(tp->subcircuit(call).patch);  // what the graph calls
    else if (devices != nullptr) callee = devices->patchOf(d);
    n.missing = callee == nullptr;
    graph::SubcircuitRef sig;
    if (n.lowered) sig = tp->subcircuit(call);
    else if (callee != nullptr) sig = graph::subcircuitSignature(*callee);
    // Inputs: an instrument's notes, the audio inputs (`in`, a sidechain), the params a wire drives.
    if (n.instrument) n.inputs.push_back({"notes", ""});
    const auto modIt = modulatedParams.find(d.id.value);
    // The callee's param names, once per patch (a big device has hundreds: no name search per port).
    const std::unordered_set<std::string_view>* params = nullptr;
    if (callee != nullptr) {
      auto [it, fresh] = paramsOf.try_emplace(callee);
      if (fresh)
        for (graph::NodeIndex k = 0; k < callee->nodeCount(); ++k)
          if (callee->node(k).kind == graph::NodeKind::Param) it->second.insert(callee->nodeName(k));
      params = &it->second;
    }
    bool firstAudio = true;
    for (const graph::SubcircuitPort& sp : sig.inputs) {
      if (n.instrument) break;
      if (sp.type.rate == graph::Rate::Const) continue;  // a structural setting (a literal at the call)
      if (params != nullptr && params->count(sp.name) != 0) continue;
      // TX.patching: `<param>_add` is where a param's added wires enter (the VCA's value): drawn as the param's pin.
      if (params != nullptr && sp.name.size() > 4 && sp.name.ends_with("_add") &&
          params->count(std::string_view(sp.name).substr(0, sp.name.size() - 4)) != 0)
        continue;
      // The main input: no label (TX.all-free: every block's, on the path or off it).
      n.inputs.push_back({sp.name, firstAudio ? std::string() : sp.name});
      firstAudio = false;
    }
    if (sig.inputs.empty() && !n.instrument) n.inputs.push_back({"in", ""});
    if (modIt != modulatedParams.end())
      for (const std::string& prm : modIt->second) {
        if (n.input(prm) >= 0) continue;  // TX.patching: a wired input already has its pin
        const doc::DeviceParamInfo* pi = info ? info->param(prm) : nullptr;
        n.inputs.push_back({prm, pi && !pi->label.empty() ? pi->label : prm, true});
      }
    // TX.all-free: where a wire into its main port ends — a meta module's chain input (Device::chainInput), else the first.
    if (doc::isMetaDevice(d) && !n.instrument)
      if (const meta::Type* t = meta::findType(doc::metaDeviceType(d))) {
        const int32_t ci = doc::metaChainInput(d, *t);
        n.mainIn = ci < 0 ? -1 : n.input(t->inputs[static_cast<size_t>(ci)].name);
      }
    bool firstOut = true;
    for (const graph::SubcircuitPort& sp : sig.outputs) {
      n.outputs.push_back({sp.name, firstOut ? std::string() : sp.name});
      firstOut = false;
    }
    if (n.outputs.empty()) n.outputs.push_back({"out", ""});
    sizeBlock(n, 96.0f);
    // GU.5b: an atom block is its circuit symbol, a value block a small knob (project_patch.h Node::symbol / valueKnob).
    if (doc::isAtomDevice(d) && !n.expanded) atomSymbol(n, d);
    if (doc::isValueDevice(d) && !n.expanded) {
      n.valueKnob = true;
      n.groupPanel = true;
      std::erase_if(n.inputs, [](const Port& q) { return !q.param; });  // (the patch has no audio input)
      n.mainIn = -1;
      n.w = m::kValueKnobW;
      n.h = m::kValueKnobH;
      for (Port& q : n.inputs)
        if (q.name == doc::kValueParam) {  // a wire into its control ends on the knob (the knob element's centre)
          q.anchored = true;
          q.ax = n.w * 0.5f;
          q.ay = n.h * 0.5f;
          q.aclear = n.w * 0.5f;
        }
    }
    // TMM.4: a chain meta device is drawn as its face (its size; the pins on the face's edges at the band's rows).
    if (std::string_view(d.patch).starts_with(doc::kMetaDevicePrefix)) {
      n.meta = true;
      const meta::Type* t = meta::findType(std::string_view(d.patch).substr(doc::kMetaDevicePrefix.size()));
      if (t != nullptr && hasFace(*t) && !n.expanded) {
        const ui::Vec2 fs = faceSize(*t);
        n.face = t;
        n.w = roundUp4(fs.x);
        n.h = roundUp4(std::max(n.h, fs.y));
      }
    }
    // AP.9: a device whose type supplies its own panel (the Arpeggiator's) is drawn as it, as a closed group is.
    doc::PanelPtr own;
    if (!n.meta && !n.missing && !n.symbol && !n.valueKnob && !n.expanded && opt.typePanel) own = opt.typePanel(d);
    if (own != nullptr && own->empty()) own = nullptr;
    // TX.mod-all: on a face or a panel a wired param whose control is visible takes no pin: its wires end on the control.
    // (Anchored ports are the last inputs, so the pins' rows stay where they were.)
    if ((n.face != nullptr || own != nullptr) && opt.controlAnchor) {
      for (Port& q : n.inputs)
        if (q.param)
          if (const std::optional<LayoutOptions::Anchor> a = opt.controlAnchor(d, q.name)) {
            q.anchored = true;
            q.ax = a->x;
            q.ay = a->y;
            q.aclear = a->clear;
          }
      if (n.face != nullptr) {
        const ui::Vec2 fs = faceSize(*n.face);
        n.h = roundUp4(std::max(rowsHeight(n), fs.y));
      }
    }
    if (own != nullptr) {
      n.typePanel = true;
      panelBlock(n, *own, d.id, nullptr);
    }
    // PB.7: a plugin block's strip params (doc::pluginStripParams): its node editor's sliders, its plugin face's first
    // knobs. A wired param shown there takes no pin: its wire ends on the control (as on a panel, TX.mod-all).
    const bool pluginBlock = !n.expanded && !n.missing && own == nullptr && doc::isPluginDevice(d);
    std::vector<uint32_t> strip;
    if (pluginBlock)
      if (const doc::Track* on = derived->devices->find(d.id).track; on != nullptr) strip = doc::pluginStripParams(p, *on, d);
    // Marks the wired params among `shown` anchored (before the pin rows are counted); place(i) gives shown[i]'s point.
    auto anchorShown = [&](const std::vector<uint32_t>& shown, bool mark, auto&& place) {
      if (!opt.controlAnchor) return;
      for (Port& q : n.inputs) {
        if (!q.param) continue;
        const std::optional<uint32_t> id = doc::pluginParamId(q.name);
        const auto at = id ? std::find(shown.begin(), shown.end(), *id) : shown.end();
        if (at == shown.end()) continue;
        if (mark) {
          q.anchored = true;
          continue;
        }
        const ui::Vec2 c = place(static_cast<size_t>(at - shown.begin()));
        q.ax = c.x;
        q.ay = c.y;
        q.aclear = 0.0f;
      }
    };
    // VP.6: a plugin device in Node mode is its editor's picture under a title strip; PB.7: its strip under the picture.
    if (pluginBlock && opt.editorFace)
      if (const std::optional<ui::Vec2> es = opt.editorFace(d); es && es->x > 0.0f && es->y > 0.0f) {
        n.editor = true;
        n.editorW = es->x;
        n.editorH = es->y;
        anchorShown(strip, true, [](size_t) { return ui::Vec2{}; });
        n.w = std::max({n.w, es->x, strip.empty() ? 0.0f : m::kStripMinW});
        // (BR.S: the foot under the picture and the strip holds the resize grip)
        n.h = std::max(rowsHeight(n), es->y + m::kEditorTitleH + pluginStripHeight(strip.size()) + m::kEditorFootH);
        const float top = m::kEditorTitleH + es->y, w = n.w;
        anchorShown(strip, false, [&](size_t i) {
          const ui::Rect g = pluginStripGroove(i, top, w);
          return ui::Vec2{(g.x0 + g.x1) * 0.5f, (g.y0 + g.y1) * 0.5f};
        });
      }
    // PB.4: any other plugin block is its plugin face (name, vendor and format, "Open editor", its params as knobs).
    if (!n.editor && pluginBlock) {
      const std::vector<uint32_t> shown = pluginFaceParams(d, strip);
      anchorShown(shown, true, [](size_t) { return ui::Vec2{}; });
      const ui::Vec2 fs = pluginFaceSize(d, strip);
      n.pluginFace = true;
      n.w = std::max(n.w, fs.x);
      n.h = std::max(rowsHeight(n), fs.y);
      const float w = n.w;
      anchorShown(shown, false, [&](size_t i) { return pluginFaceKnobAt(i, shown.size(), w); });
    }
    if (n.expanded)
      for (const ExpandedSize& e : opt.expanded)
        if (e.device == d.id) {
          n.w = roundUp4(std::max(n.w, e.w + 2.0f * m::kExpandedPad));
          n.h = roundUp4(std::max(n.h, e.h + 2.0f * m::kExpandedPad + 16.0f));
        }
    return n;
  }

  // GU.5b (docs/plans/GU.md 5a): an opened group's contents laid out as a CIRCUIT by the circuit editor's layouter
  // (graph::autoLayout: layers by signal flow left to right -- the In terminal first, the Out last --, a crossing-reducing
  // order, straightened placement, channels between the layers), on a proxy patch of its blocks (their sizes and pin
  // rows) and the wires among them. `rel`: each content's place from the capsule's top-left (TX.cable-look: the wires
  // among them are hanging cables, so the layouter's routes are not used); the capsule's size and its chain pins' row
  // (the In terminal's) follow. PF.2: the layouter's result is cached by the view (ModelCache) under the exact
  // bytes of its inputs (`key`), so a re-layout that leaves this group's contents as they were (another block resized,
  // a nudge elsewhere) does not lay it out again; never per frame.
  // MX.11: `asIn` — members drawn as the In terminal's sockets (a circuit area's left-out members): what they feed is
  // laid out as fed by In.
  // IS.8c: `again`: a second time in one build, by the sizes the kids have come out at, `unit` times their own (its own entry in
  // the cache, whose key is that of the first time and the sizes: the wires are looked at once).
  void circuitLayout(const doc::Device& g, const doc::Track& t, const std::vector<uint32_t>& kids, Node& c,
                     std::vector<graph::Point2>& rel, std::span<const doc::DeviceId> asIn = {}, bool again = false, float unit = 1.0f) {
    const size_t n = kids.size();
    // The proxy patch's port counts (as graph::Patch makes them): the In terminal an Input node (1 in, 1 out), the Out
    // terminal an Output node (1 in), a block a subcircuit of its ports.
    auto ins = [&](size_t i) -> uint32_t {
      return i == 0 || i + 1 == n ? 1u : static_cast<uint32_t>(std::min<size_t>(out.nodes[kids[i]].inputs.size(), graph::kMaxPorts));
    };
    auto outs = [&](size_t i) -> uint32_t {
      return i + 1 == n ? 0u : i == 0 ? 1u : static_cast<uint32_t>(std::min<size_t>(out.nodes[kids[i]].outputs.size(), graph::kMaxPorts));
    };
    auto inY = [&](const Node& k, uint32_t j) { return j < k.inputs.size() && k.inputs[j].anchored ? k.inputs[j].ay : pinOffset(k, j, true); };
    // PF.2: the layouter's inputs, serialised (the cache key): sizes, port names and rows, then the wires.
    std::string key;
    const ModelCache::Entry* first = nullptr;
    if (again && opt.layoutCache != nullptr)
      if (const auto it = opt.layoutCache->entries.find(g.id.value); it != opt.layoutCache->entries.end() && it->second.used == opt.layoutCache->epoch) first = &it->second;
    key.reserve(256 + 64 * n + (first != nullptr ? first->key.size() : 0));  // SW.P3: grown once, not per append
    if (first != nullptr) key = first->key;
    auto put = [&](const void* data, size_t bytes) { key.append(static_cast<const char*>(data), bytes); };
    auto putU = [&](uint32_t u) { put(&u, sizeof u); };
    auto putF = [&](float f) { put(&f, sizeof f); };
    auto putS = [&](std::string_view sv) {
      putU(static_cast<uint32_t>(sv.size()));
      put(sv.data(), sv.size());
    };
    putU(static_cast<uint32_t>(n));
    if (again) putF(unit);
    for (size_t i = 0; i < n; ++i) {
      const Node& k = out.nodes[kids[i]];
      const uint32_t ni = ins(i), no = outs(i);
      putF(k.w), putF(k.h), putU(ni), putU(no);
      for (uint32_t j = 0; j < ni; ++j) {
        putF(inY(k, j));
        if (first == nullptr && i != 0 && i + 1 != n) putS(k.inputs[j].name);
      }
      for (uint32_t j = 0; j < no; ++j) {
        putF(pinOffset(k, j, false));
        if (first == nullptr && i != 0 && i + 1 != n) putS(k.outputs[j].name);
      }
    }
    // The wires among the contents (one into a block inside a nested group counts as into that group).
    auto kidOf = [&](doc::DeviceId d, std::string_view port, bool source) -> int32_t {
      if (!asIn.empty() && std::find(asIn.begin(), asIn.end(), d) != asIn.end()) return source ? 0 : -1;
      if (d == g.id) {
        if (port != (source ? doc::kGroupInPort : doc::kGroupOutPort)) return -1;
        return source ? 0 : static_cast<int32_t>(n) - 1;
      }
      const doc::DeviceId c = d.valid() ? childOf(d, g.id) : doc::DeviceId{};
      if (!c.valid()) return -1;  // PF.2: most of the track's wires, at once
      for (size_t i = 1; i + 1 < n; ++i) {
        const Node& k = out.nodes[kids[i]];
        if (k.device == d || (k.group && k.device == c)) return static_cast<int32_t>(i);
      }
      return -1;
    };
    struct Link {
      uint32_t a, ap, b, bp;
    };
    std::vector<Link> links;
    const auto findLinks = [&] {
      for (const doc::Wire* wp : asIn.empty() ? wiresWithin(g.id, t) : wiresOn(t)) {  // (SW.P3: the ones kidOf can take)
        const doc::Wire& w = *wp;
        if (w.fromNoteSource() || statusOf(w.id) == doc::WireStatus::Invalid) continue;
        const int32_t a = kidOf(w.from, w.port, true), b = kidOf(w.to, w.param, false);
        if (a < 0 || b < 0 || a == b) continue;
        const size_t ua = static_cast<size_t>(a), ub = static_cast<size_t>(b);
        const Node& ka = out.nodes[kids[ua]];
        const Node& kb = out.nodes[kids[ub]];
        // A closed group's block names a port of a block inside it "<port>@<id>" (portKey); an opened one: its chain pin.
        int32_t ap = ua == 0 ? 0 : keyedOutput(ka, w.from, w.port);
        int32_t bp = ub + 1 == n ? 0 : keyedInput(kb, w.to, w.param);
        if (w.port.empty() || ap < 0) ap = 0;
        if (w.param.empty()) bp = kb.mainIn > 0 ? kb.mainIn : 0;
        if (bp < 0) bp = kb.mainIn > 0 ? kb.mainIn : 0;
        if (static_cast<uint32_t>(ap) >= outs(ua) || static_cast<uint32_t>(bp) >= ins(ub)) continue;
        links.push_back({static_cast<uint32_t>(ua), static_cast<uint32_t>(ap), static_cast<uint32_t>(ub), static_cast<uint32_t>(bp)});
        putU(links.back().a), putU(links.back().ap), putU(links.back().b), putU(links.back().bp);
      }
    };
    if (first == nullptr) findLinks();
    ModelCache* cache = opt.layoutCache;
    ModelCache::Entry* entry = nullptr;
    bool hit = false;
    if (cache != nullptr) {
      entry = &cache->entries[again ? g.id.value | 0x80000000u : g.id.value];
      entry->used = cache->epoch;
      hit = entry->key == key && entry->pos.size() == n;
      ++(hit ? cache->hits : cache->misses);
    }
    std::vector<graph::Point2> fresh;
    std::vector<graph::Point2>& pos = entry != nullptr ? entry->pos : fresh;
    if (!hit) {
      std::string whole;
      if (first != nullptr) whole = key, findLinks(), key = std::move(whole);  // (it adds them to the key)
      graph::Patch lp;
      std::vector<graph::NodeIndex> v(n);
      for (size_t i = 0; i < n; ++i) {
        const Node& k = out.nodes[kids[i]];
        if (i == 0) v[i] = lp.addInput("in", graph::PortType{});
        else if (i + 1 == n) v[i] = lp.addOutput("out", graph::PortType{});
        else {
          graph::SubcircuitRef ref;
          ref.patch = "block";
          for (const Port& q : k.inputs) ref.inputs.push_back({q.name, graph::PortType{}, true});
          for (const Port& q : k.outputs) ref.outputs.push_back({q.name, graph::PortType{}, false});
          v[i] = lp.addSubcircuit(std::move(ref));
        }
      }
      graph::LayoutGeometry geo;
      geo.shape.resize(lp.nodeCount());
      geo.inPinY.assign(lp.portCount(), 0.0f);
      geo.outPinY.assign(lp.portCount(), 0.0f);
      for (size_t i = 0; i < n; ++i) {
        const Node& k = out.nodes[kids[i]];
        geo.shape[v[i]] = {k.w, k.h};
        for (uint32_t j = 0; j < lp.node(v[i]).numInputs; ++j) geo.inPinY[lp.flatInput(v[i], j)] = inY(k, j);
        for (uint32_t j = 0; j < lp.node(v[i]).numOutputs; ++j) geo.outPinY[lp.flatOutput(v[i], j)] = pinOffset(k, j, false);
      }
      for (const Link& l : links)
        (void)lp.connect(graph::PortRef{v[l.a], static_cast<uint16_t>(l.ap)}, graph::PortRef{v[l.b], static_cast<uint16_t>(l.bp)});
      graph::AutoLayoutOptions lo;
      lo.layerGap = 20.0f * unit;
      lo.nodeGap = 20.0f * unit;
      (void)graph::autoLayout(lp, geo, lo);
      pos.clear();
      for (size_t i = 0; i < n; ++i) pos.push_back({lp.layout(v[i]).x, lp.layout(v[i]).y});
      if (entry != nullptr) entry->key = std::move(key);
    }
    float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
    for (size_t i = 0; i < n; ++i) {
      const graph::Point2 l = pos[i];
      x0 = std::min(x0, l.x), y0 = std::min(y0, l.y);
      x1 = std::max(x1, l.x + out.nodes[kids[i]].w), y1 = std::max(y1, l.y + out.nodes[kids[i]].h);
    }
    const float ox = m::kCapsulePad - x0, oy = m::kCapsuleTitle + m::kCapsulePad - y0;
    rel.clear();
    rel.reserve(n);
    for (size_t i = 0; i < n; ++i) rel.push_back({pos[i].x + ox, pos[i].y + oy});
    c.w = roundUp4(std::max(x1 - x0 + 2.0f * m::kCapsulePad, 96.0f));
    c.h = roundUp4(std::max(y1 - y0 + m::kCapsuleTitle + 2.0f * m::kCapsulePad, m::kCapsuleTitle + 48.0f));
    c.pinTop = rel[0].y + pinOffset(out.nodes[kids[0]], 0, false);
  }

  // TX.groups: a group device's capsule (project_patch.h Node::group) and, opened, its terminals and members. GU.2: a
  // member that is a group is drawn the same way inside it (recursively): opened, its capsule inside the parent's with
  // its own terminals and members; closed, a block of the parent's. The capsule node is added before its contents (it is
  // painted under them and hit after them). An instrument group (only the outermost group fed notes: doc::voiceContexts)
  // is drawn as an instrument (Node::instrument, its polyphony).
  // TX.cable-look: the control (its key on the group's block, "value@<id>") a closed group's main input is added to
  // inside: every wire from its In goes into one `add` atom whose only other feed is a value block (the Phase
  // Accumulator: In -> `hz + freq` <- Frequency), while a wire enters that main input. "" when nothing is wired into it
  // (its port stays to be plugged) or the signal does anything else inside (it keeps its pin).
  std::string addedControl(const doc::Device& g, const doc::Track& t, const Node& c) const {
    const std::vector<const doc::Wire*>& wires = wiresTouching(g.id, t);  // PF.2: every wire here touches g or a device inside it
    if (std::none_of(wires.begin(), wires.end(), [&](const doc::Wire* w) {
          return !w->toMixer() && w->to == g.id && w->param.empty() && statusOf(w->id) != doc::WireStatus::Invalid;
        }))
      return {};
    const doc::Device* sum = nullptr;
    for (const doc::Wire* wp : wires) {
      const doc::Wire& w = *wp;
      if (w.fromNoteSource() || w.from != g.id || w.port != doc::kGroupInPort || statusOf(w.id) == doc::WireStatus::Invalid) continue;
      const doc::Device* d = deviceOf(w.to);
      if (d == nullptr || doc::atomDeviceName(*d) != "add" || (sum != nullptr && sum != d)) return {};
      sum = d;
    }
    if (sum == nullptr) return {};
    const doc::Device* value = nullptr;
    for (const doc::Wire* wp : within(sum->id, g.id) ? wires : wiresOn(t)) {  // (a cable out of its In to a block elsewhere)
      const doc::Wire& w = *wp;
      if (w.to != sum->id || statusOf(w.id) == doc::WireStatus::Invalid || (w.from == g.id && w.port == doc::kGroupInPort)) continue;
      const doc::Device* d = w.fromNoteSource() ? nullptr : deviceOf(w.from);
      if (d == nullptr || !doc::isValueDevice(*d) || !(w.port.empty() || w.port == doc::kValueOutput) || value != nullptr) return {};
      value = d;
    }
    return value == nullptr ? std::string() : portKey(c, value->id, std::string(doc::kValueParam));
  }

  // Group `g`'s contents at any depth and its ports for the connections crossing its edge (into a block inside it:
  // "<param>@<id>", labelled with the param; out of one: "<port>@<id>"), in the order the wires first cross it — a closed
  // block's ports, and (BR.patch-io) an opened capsule's frame sockets: the same set and keys either way. PF.2: found
  // once per document (DocDerived::closed): they depend on the wires alone.
  DocDerived::Closed& crossings(const doc::Device& g, const doc::Track& t) {
    DocDerived::Closed& cd = derived->closed[g.id.value];
    if (cd.made) return cd;
    cd.made = true;
    cd.inner = insideOf(g.id);
    auto inside = [&](doc::DeviceId d) { return d.valid() && within(d, g.id); };  // g or in cd.inner
    auto has = [](const std::vector<Port>& v, const std::string& key) {
      return std::any_of(v.begin(), v.end(), [&](const Port& q) { return q.name == key; });
    };
    Node probe;  // (portKey's reading of the group's own block)
    probe.device = g.id;
    for (const doc::Wire* wp : wiresTouching(g.id, t)) {
      const doc::Wire& w = *wp;
      if (statusOf(w.id) == doc::WireStatus::Invalid) continue;
      // BR.F: g's own main output / params are its outside (a wire from them back into a block inside crosses its edge,
      // as one from a block inside into g's main input does); its In and Out terminals are inside.
      const bool from = !w.fromNoteSource() && inside(w.from) && !(w.from == g.id && w.port != doc::kGroupInPort);
      const bool to = !w.toMixer() && inside(w.to) && !(w.to == g.id && w.param != doc::kGroupOutPort);
      if (from == to) continue;  // inside (or outside) the group altogether
      if (to && w.to != g.id) {
        std::string key = portKey(probe, w.to, w.param);
        if (!has(cd.ins, key)) cd.ins.push_back({std::move(key), w.param, true});
      }
      if (from && w.from != g.id) {
        std::string key = portKey(probe, w.from, w.port);
        if (!has(cd.outs, key)) cd.outs.push_back({std::move(key), w.port});
      }
    }
    return cd;
  }

  // MX.4 (Q?-MX.3-a option 2): closed group `c` drawn as its panel puts the pin of each port a "jack" element shows on
  // that jack (Port::jack): an Input binding — the group's own main input ("": c's main input) or param, or an input of a
  // block inside ("<name>@<id>", the key its crossing wires use) — or a Signal binding — the group's output ("y": output
  // 0) or a block inside's output ("<port>@<id>"). A port no wire crosses yet is added, so the jack takes a cable. Read
  // from the document's panel (a jack is always shown: its visibility condition is not asked).
  void panelJacks(const doc::Device& g, Node& c) const {
    if (!g.hasPanel()) return;
    for (const doc::PanelElement& e : g.panel->elements) {
      if (e.kind != "jack") continue;
      const doc::Binding* b = e.binding(0);
      if (b == nullptr || !b->device.valid() || !b->meta.empty()) continue;
      const bool input = b->kind == doc::BindingKind::Input;
      if (!input && (b->kind != doc::BindingKind::Signal || b->name.empty())) continue;
      std::vector<Port>& ports = input ? c.inputs : c.outputs;
      int32_t k = -1;
      if (b->device == g.id) {
        k = input && b->name.empty() ? c.mainIn : input ? c.input(b->name) : c.output(b->name);
        if (k < 0 && input && !b->name.empty()) {  // a param of the group itself, not wired yet
          ports.push_back({b->name, b->name, true});
          k = static_cast<int32_t>(ports.size()) - 1;
        }
      } else {
        const std::string key = portKey(c, b->device, b->name);
        k = input ? c.input(key) : c.output(key);
        if (k < 0) {
          ports.push_back({key, b->name, input && !b->name.empty()});
          k = static_cast<int32_t>(ports.size()) - 1;
        }
      }
      if (k < 0 || static_cast<size_t>(k) >= ports.size()) continue;
      Port& q = ports[static_cast<size_t>(k)];
      if (input) q.param = !b->name.empty();  // a main input is a signal path (drawn solid), not a param
      q.anchored = false;  // (a jack, not a control: its wire ends on the jack)
      q.anchorKey.clear();
      q.jack = true;
      q.jackElement = e.id;
      q.jx = e.x + e.w * 0.5f;
      q.jy = e.y + e.h * 0.5f;
    }
  }

  // MX.11: the circuit area of panel `pnl` (panel.h kCircuitKind; its first, the one drawn into), null: none.
  static const doc::PanelElement* circuitArea(const doc::Panel& pnl) noexcept {
    for (const doc::PanelElement& e : pnl.elements)
      if (e.kind == doc::kCircuitKind) return &e;
    return nullptr;
  }

  // MX.11 (project_patch.h Node "CIRCUIT AREAS"): closed group `g`'s node `ci` holds its interior in circuit area `e` —
  // `shown` the members drawn as blocks there (in list order), `left` those it leaves out (the face shows them). Its
  // In / Out socket strips, its kids (each a block as anywhere: a group closed, recursively with its own area) and their
  // places in the group: the circuit layout's, or the one stored there. Placed in the area by placeAreas.
  void areaContents(uint32_t ci, uint32_t band, const doc::Device& g, const doc::Track& t, const graph::Patch* tp,
                    const doc::PanelElement& e, const std::vector<const doc::Device*>& members, const std::vector<doc::DeviceId>& shown,
                    const std::vector<doc::DeviceId>& left) {
    auto member = [&](doc::DeviceId id) -> const doc::Device* {
      for (const doc::Device* d : members)
        if (d->id == id) return d;
      return nullptr;
    };
    const size_t ai = areas.size();
    areas.emplace_back();  // (before the kids: an outer area is placed before its kids' own)
    areas[ai].node = ci;
    areas[ai].rx = e.x, areas[ai].ry = e.y, areas[ai].rw = e.w, areas[ai].rh = e.h;
    // (copied: out.nodes grows below)
    const bool lowered = out.nodes[ci].lowered;
    const graph::NodeId call = out.nodes[ci].call;
    auto terminal = [&](bool in) {
      Node k;
      k.kind = NodeKind::Terminal;
      k.band = band;
      k.device = g.id;
      k.group = true;  // (its sockets' "<port>@<id>" name the left-out member: a cable drawn from one is that member's)
      k.title = in ? "In" : "Out";
      if (!in) k.inputs.push_back({std::string(doc::kGroupOutPort), ""});
      k.w = m::kTerminalW;
      k.h = m::kTerminalH;
      k.lowered = lowered;
      k.call = call;
      k.capsule = ci;
      return k;
    };
    // In's sockets: each left-out member's port that feeds a shown block or the group's Out (by the track's wires, in
    // the order the area names the members).
    Node in = terminal(true);
    auto inShown = [&](doc::DeviceId d) {
      for (const doc::DeviceId k : shown)
        if (within(d, k)) return true;
      return false;
    };
    const std::vector<const doc::Wire*>& wires = wiresOn(t);
    for (const doc::DeviceId l : left)
      for (const doc::Wire* wp : wires) {
        const doc::Wire& w = *wp;
        if (w.fromNoteSource() || w.from != l || statusOf(w.id) == doc::WireStatus::Invalid) continue;
        if (!(w.to == g.id ? w.param == doc::kGroupOutPort : !w.toMixer() && inShown(w.to))) continue;
        const std::string key = w.port + "@" + std::to_string(w.from.value);  // (portKey on the group's block)
        if (in.output(key) >= 0) continue;
        const doc::Device* d = member(l);
        in.outputs.push_back({key, d != nullptr ? d->name : std::string()});
      }
    std::vector<uint32_t> kids;
    kids.push_back(addNode(std::move(in)));
    ++inArea;
    for (const doc::DeviceId id : shown) {
      const doc::Device* d = member(id);
      if (d == nullptr) continue;
      const uint32_t k = doc::isGroupDevice(*d) ? groupNode(band, *d, t, tp) : addNode(deviceNode(band, *d, tp));
      out.nodes[k].pendingScale = 1.0f;  // (its size is the area's: a stored scale is not read inside it)
      out.nodes[k].capsule = ci;
      // BR.Y: what its sketch says while it is too small for its face: its equation (a panel's "equation" element), else its name.
      out.nodes[k].sketch = d->name;
      if (d->hasPanel())
        for (const doc::PanelElement& pe : d->panel->elements)
          if (pe.kind == doc::kMathEquationKind) {
            if (const std::string_view eq = pe.text(doc::kMathEquationField, ""); !eq.empty()) out.nodes[k].sketch = std::string(eq);
            break;
          }
      kids.push_back(k);
    }
    --inArea;
    kids.push_back(addNode(terminal(false)));
    Node probe;
    std::vector<graph::Point2> rel;
    circuitLayout(g, t, kids, probe, rel, left);
    Node& o = out.nodes[ci];
    o.areaIn = kids.front();
    o.areaOut = kids.back();
    for (size_t i = 1; i + 1 < kids.size(); ++i) {
      graph::Point2 r = rel[i];
      const doc::DeviceId d = out.nodes[kids[i]].device;
      if (const std::optional<graph::Point2> at = placeIn(d, g.id)) r = *at;
      else if (opt.layoutCache != nullptr) opt.layoutCache->placed.push_back({d.value, g.id.value, r.x, r.y, false, out.nodes[kids[i]].w, out.nodes[kids[i]].h});
      o.areaKids.push_back(kids[i]);
      areas[ai].rel.push_back({kids[i], r});
    }
  }

  // MX.11: every area's kids and sockets where its group is now (layout(), after every block has its place and scale;
  // outer areas first, so a kid that holds an area of its own is placed and scaled before that area is). Each kid at its
  // own size × the area's scale, the box they span (with the sockets' room) centred in the area.
  void placeAreas() {
    for (const Area& a : areas) {
      Node& o = out.nodes[a.node];
      const float S = o.scale;
      o.areaX = o.x + a.rx * S, o.areaY = o.y + a.ry * S, o.areaW = a.rw * S, o.areaH = a.rh * S;
      float x0 = 0.0f, y0 = 0.0f, x1 = 1.0f, y1 = 1.0f;
      for (size_t i = 0; i < a.rel.size(); ++i) {
        const Node& k = out.nodes[a.rel[i].first];
        const graph::Point2 r = a.rel[i].second;
        if (i == 0) x0 = r.x, y0 = r.y, x1 = r.x + k.w, y1 = r.y + k.h;
        x0 = std::min(x0, r.x), y0 = std::min(y0, r.y), x1 = std::max(x1, r.x + k.w), y1 = std::max(y1, r.y + k.h);
      }
      const float iw = x1 - x0 + 2.0f * m::kAreaSideRoom, ih = y1 - y0 + 2.0f * m::kAreaPad;
      // MX.18: no floor on the scale (an interior nested N deep is drawn at the product of N of these; the view roots
      // itself in the interior it is inside, LayoutOptions::root, so what is on screen is never far from scale 1).
      float k = std::max(1e-30f, std::min({o.areaW / iw, o.areaH / ih, S}));
      if (opt.root.valid() && o.device == opt.root) {
        // The root: its interior at scale 1 with its origin at (0, 0) — the module around it placed and sized from
        // there (1 / its own fit; whatever an outer area made of it is not on screen and is pruned).
        const float fit = std::max(1e-30f, std::min({a.rw / iw, a.rh / ih, 1.0f}));
        scaleBy(o, 1.0f / (fit * o.scale));
        const float R = o.scale;
        o.areaW = a.rw * R, o.areaH = a.rh * R;
        o.areaX = -((o.areaW - iw) * 0.5f + (m::kAreaSideRoom - x0));
        o.areaY = -((o.areaH - ih) * 0.5f + (m::kAreaPad - y0));
        o.x = o.areaX - a.rx * R, o.y = o.areaY - a.ry * R;
        o.rootHost = true;
        o.minZoom = o.boxZoom = o.sketchZoom = 0.0f;  // (what an outer area made of it: its area is edited at every zoom)
        o.frameScale = 1.0f;
        k = 1.0f;
        rootNode = a.node;
      }
      o.areaScale = k;
      const float ox = o.areaX + (o.areaW - iw * k) * 0.5f + (m::kAreaSideRoom - x0) * k;
      const float oy = o.areaY + (o.areaH - ih * k) * 0.5f + (m::kAreaPad - y0) * k;
      o.areaOx = static_cast<double>(ox), o.areaOy = static_cast<double>(oy);
      const float minZoom = m::kAreaEditZoom / k, boxZoom = m::kAreaDetailZoom / k, sketchZoom = m::kAreaSketchZoom / k;
      for (const auto& [kid, r] : a.rel) {
        Node& n = out.nodes[kid];
        if (n.scale != 1.0f) {  // (a model built once: never; kept exact if a kid ever came here scaled)
          const float back = 1.0f / n.scale;
          scaleBy(n, back);
        }
        scaleBy(n, k);
        n.x = ox + r.x * k;
        n.y = oy + r.y * k;
        n.frameScale = k;
        n.minZoom = minZoom, n.boxZoom = n.mathOp ? sketchZoom : boxZoom, n.sketchZoom = sketchZoom;
        n.level = static_cast<uint8_t>(o.level + 1);  // CB.2 (outer areas first: o's is set)
      }
      for (const uint32_t t : {o.areaIn, o.areaOut}) {
        Node& n = out.nodes[t];
        const bool in = t == o.areaIn;
        n.x = in ? o.areaX : o.areaX + o.areaW;
        n.y = o.areaY;
        n.w = 0.0f;
        n.h = o.areaH;
        n.scale = k;
        n.minZoom = minZoom, n.boxZoom = boxZoom, n.sketchZoom = sketchZoom;
        n.level = static_cast<uint8_t>(o.level + 1);
        std::vector<Port>& ports = in ? n.outputs : n.inputs;
        for (size_t i = 0; i < ports.size(); ++i) ports[i].y = o.areaH * static_cast<float>(i + 1) / static_cast<float>(ports.size() + 1);
      }
    }
  }

  // BR22.B: the strip of group `g` (node `host`: opened, or closed without a panel; Node::strip).
  void addStrip(uint32_t host, const doc::Device& g) {
    if (inArea != 0) return;  // (a circuit area's blocks are placed and shown by its own scale)
    const doc::Device* mix = derived->devices->mixBlock(g.id);
    Node s;
    s.kind = NodeKind::Strip;
    s.band = out.nodes[host].band;
    s.device = g.id;
    s.capsule = host;
    s.groupPanel = true;
    s.h = doc::kStripH;
    s.w = 1.0f;  // (placeStrips)
    s.mixBar = mix != nullptr || derived->devices->offers(g);
    if (mix != nullptr) {
      s.inputs.push_back({std::string(doc::kValueParam) + "@" + std::to_string(mix->id.value), "", true});
      s.inputs.back().anchored = true;
      if (out.nodes[host].groupOpen) s.inner.push_back(mix->id);
    }
    const uint32_t at = addNode(std::move(s));
    out.nodes[host].strip = at;
  }
  // … at their groups' final rects and scales; a closed group's own port of the Mix lands on the bar.
  void placeStrips() {
    for (Node& s : out.nodes) {
      if (s.kind != NodeKind::Strip) continue;
      Node& g = out.nodes[s.capsule];
      if (g.groupOpen && !out.nudged) continue;  // IS.8: that layout has put it among what is in the group
      const float k = g.groupOpen ? (g.groupIn != kNone ? out.nodes[g.groupIn].scale : 1.0f) : g.scale;
      const float w = g.groupOpen ? std::clamp(g.w / k - 2.0f * m::kStripInset, m::kStripOsOnlyW, s.mixBar ? m::kStripMaxW : m::kStripOsOnlyW) : g.w / k;
      s.scale = k;
      s.w = std::floor(w) * k, s.h = doc::kStripH * k;
      s.x = g.groupOpen ? g.x + g.w - s.w - m::kStripInset * k : g.x;
      s.y = g.y + g.h - s.h - (g.groupOpen ? m::kStripFoot : 0.0f);
      if (s.inputs.empty()) continue;
      const float ax = 0.5f * (8.0f * k + s.w - (8.0f + doc::kStripOsW + 6.0f) * k), ay = 0.5f * s.h;
      s.inputs[0].ax = ax, s.inputs[0].ay = ay;
      if (g.groupOpen) continue;
      for (Port& q : g.inputs)
        if (q.name == s.inputs[0].name) q.anchored = true, q.ax = s.x - g.x + ax, q.ay = s.y - g.y + ay;
    }
  }

  uint32_t groupNode(uint32_t band, const doc::Device& g, const doc::Track& t, const graph::Patch* tp) {
    Node c;
    c.kind = NodeKind::Device;
    c.band = band;
    c.device = g.id;
    c.active = g.active;
    c.bypassable = true;  // BP.1: every group is a module
    // (a compact Math face: its equation box and no scopes — modules.h mathPanelCompact)
    c.mathOp = g.panel != nullptr && doc::mathPanelOp(*g.panel);  // MX.18
    c.bypassHover = g.panel != nullptr && doc::mathPanelCompact(*g.panel) &&
                    std::any_of(g.panel->elements.begin(), g.panel->elements.end(), [](const doc::PanelElement& e) { return e.kind == "equation"; });
    c.group = true;
    c.groupOpen = inArea == 0 && !closedGroup(g.id);  // MX.11: in a circuit area every group is closed
    // Its stage says it for the head of the track's path (IG.1-2, no extra pass); any other group — off the path (BR22.C:
    // a second instrument beside the first), nested — asks the voice contexts, made once per build at the first one.
    if (!g.group.valid())
      for (const doc::ChainStage& s : *bandStages)
        if (s.device == &g) c.instrument = s.in == doc::ChainSignal::Notes;
    if (!c.instrument) {
      if (!derived->contexts) derived->contexts.emplace(doc::voiceContexts(p));
      c.instrument = derived->contexts->blockOf(g.id) != nullptr;
    }
    if (c.instrument) {
      const doc::GroupPolyphony gp = doc::groupPolyphony(g);
      c.voices = gp.mono ? 1u : gp.voices;
    }
    c.title = g.name.empty() ? std::string("Group") : g.name;
    const graph::NodeIndex call = callOf(tp, g.id);
    c.lowered = call != graph::kNone;
    if (c.lowered) c.call = tp->node(call).id;
    c.inputs.push_back({"x", ""});
    c.outputs.push_back({"y", ""});
    const std::vector<const doc::Device*>& members = [&]() -> const std::vector<const doc::Device*>& {
      const auto [it, made] = derived->members.try_emplace(g.id.value);
      if (made) {
        if (const auto in = derived->inside.find(g.id.value); in != derived->inside.end()) it->second = in->second;
        std::erase_if(it->second, [](const doc::Device* d) { return doc::isGroupMixBlock(*d); });  // BR22.B: the strip is it
      }
      return it->second;
    }();
    auto terminal = [&](bool in) {
      Node k;
      k.kind = NodeKind::Terminal;
      k.band = band;
      k.device = g.id;
      k.title = in ? "In" : "Out";
      if (in) k.outputs.push_back({std::string(doc::kGroupInPort), ""});
      else k.inputs.push_back({std::string(doc::kGroupOutPort), ""});
      k.w = m::kTerminalW;
      k.h = m::kTerminalH;
      k.lowered = c.lowered;
      k.call = c.call;
      return k;
    };
    // The inner layout (relative to the capsule): In, the members in list order, Out, on one spine; members' nudges.
    auto innerLayout = [&](const std::vector<const Node*>& kids, std::vector<graph::Point2>& rel) {
      float spine = 0.0f;
      for (const Node* k : kids) spine = std::max(spine, spineOf(*k));
      const float innerSpine = m::kCapsuleTitle + m::kCapsulePad + spine;
      float x = m::kCapsulePad, bottom = m::kCapsuleTitle + 48.0f;
      for (const Node* k : kids) {
        rel.push_back({x, innerSpine - spineOf(*k)});
        bottom = std::max(bottom, rel.back().y + k->h);
        x += k->w + m::kNodeGap * 0.75f;
      }
      c.w = roundUp4(x - m::kNodeGap * 0.75f + m::kCapsulePad);
      c.h = roundUp4(bottom + m::kCapsulePad);
      c.pinTop = innerSpine;
    };
    if (!c.groupOpen) {
      // Closed: one block holding a miniature of its own contents (each box and wire in its unit square); a nested group
      // is one box there. PF.2: drawn as its panel, it has no miniature (not made).
      if (!g.hasPanel()) {
        std::vector<Node> kids;
        kids.push_back(terminal(true));
        for (const doc::Device* d : members) {
          if (doc::isGroupDevice(*d)) {
            Node b;
            b.kind = NodeKind::Device;
            b.device = d->id;
            b.title = d->name.empty() ? std::string("Group") : d->name;
            b.w = m::kClosedGroupW;
            b.h = m::kClosedGroupH;
            kids.push_back(std::move(b));
          } else {
            kids.push_back(scaledNow(deviceNode(band, *d, tp)));
          }
        }
        kids.push_back(terminal(false));
        std::vector<const Node*> kp;
        for (const Node& k : kids) kp.push_back(&k);
        std::vector<graph::Point2> rel;
        innerLayout(kp, rel);
        float x0 = 0.0f, y0 = 0.0f, x1 = c.w, y1 = c.h;
        for (size_t i = 0; i < kids.size(); ++i) {  // (BR.H: the row; the members' places are the opened group's)
          x0 = std::min(x0, rel[i].x - m::kCapsulePad), y0 = std::min(y0, rel[i].y - m::kCapsulePad);
          x1 = std::max(x1, rel[i].x + kids[i].w + m::kCapsulePad), y1 = std::max(y1, rel[i].y + kids[i].h + m::kCapsulePad);
        }
        const float sw = std::max(1.0f, x1 - x0), sh = std::max(1.0f, y1 - y0);
        for (size_t i = 0; i < kids.size(); ++i)
          c.mini.push_back({(rel[i].x - x0) / sw, (rel[i].y - y0) / sh, (rel[i].x + kids[i].w - x0) / sw,
                            (rel[i].y + kids[i].h - y0) / sh, kids[i].kind == NodeKind::Terminal, kids[i].title});
        // The box a device of the group stands in: its own, or the nested group's it sits in (any depth).
        auto kidOf = [&](doc::DeviceId d, std::string_view port, bool source) -> int32_t {
          if (d == g.id)
            return port == (source ? doc::kGroupInPort : doc::kGroupOutPort) ? (source ? 0 : static_cast<int32_t>(kids.size()) - 1) : -1;
          const doc::DeviceId holder = d.valid() ? childOf(d, g.id) : doc::DeviceId{};  // (SW.P2: as circuitLayout's)
          if (!holder.valid()) return -1;  // PF.2
          for (size_t i = 1; i + 1 < kids.size(); ++i)
            if (kids[i].device == d || (doc::isGroupDevice(*members[i - 1]) && kids[i].device == holder))
              return static_cast<int32_t>(i);
          return -1;
        };
        for (const doc::Wire* wp : wiresWithin(g.id, t)) {  // (SW.P3: the ones kidOf can take)
          const doc::Wire& w = *wp;
          if (w.fromNoteSource() || statusOf(w.id) == doc::WireStatus::Invalid) continue;
          const int32_t a = kidOf(w.from, w.port, true), b = kidOf(w.to, w.param, false);
          if (a < 0 || b < 0 || a == b) continue;
          const Node::MiniBox& ma = c.mini[static_cast<size_t>(a)];
          const Node::MiniBox& mb = c.mini[static_cast<size_t>(b)];
          c.miniWires.push_back({ma.x1, (ma.y0 + ma.y1) * 0.5f});
          c.miniWires.push_back({mb.x0, (mb.y0 + mb.y1) * 0.5f});
        }
      }
      // Everything inside it at any depth (wires to and from them end on the block, as a rack's do) and their ports that
      // cross its edge.
      DocDerived::Closed& cd = crossings(g, t);
      c.inputs.insert(c.inputs.end(), cd.ins.begin(), cd.ins.end());
      c.outputs.insert(c.outputs.end(), cd.outs.begin(), cd.outs.end());
      c.inner = cd.inner;
      // MX.11: a circuit area draws the members it does not leave out as blocks of their own: what is inside them is
      // theirs (a wire to one ends on it, not on this block), so neither it nor its crossing ports are this block's.
      const doc::PanelElement* area = g.hasPanel() ? circuitArea(*g.panel) : nullptr;
      std::vector<doc::DeviceId> shown, left;
      if (area != nullptr) {
        for (size_t s = 1; s < area->bindings.size(); ++s)
          if (area->bindings[s].kind == doc::BindingKind::Data && area->bindings[s].device.valid()) left.push_back(area->bindings[s].device);
        for (const doc::Device* d : members)
          if (std::find(left.begin(), left.end(), d->id) == left.end()) shown.push_back(d->id);
        auto inShown = [&](doc::DeviceId d) {
          for (const doc::DeviceId k : shown)
            if (within(d, k)) return true;
          return false;
        };
        std::erase_if(c.inner, inShown);
        auto keyInShown = [&](const Port& q) {
          const size_t at = q.name.rfind('@');
          return at != std::string::npos && inShown(doc::DeviceId{static_cast<uint32_t>(std::stoul(q.name.substr(at + 1)))});
        };
        for (std::vector<Port>* ports : {&c.inputs, &c.outputs})  // (the group's own main port first: kept)
          if (!ports->empty()) ports->erase(std::remove_if(ports->begin() + 1, ports->end(), keyInShown), ports->end());
      }
      // GU.5: drawn as its panel, a wire into a control inside the group that an element shows ends on that element (no
      // pin: TX.mod-all's anchored port, its key "<name>@<id>" as the panel face answers it). Anchored ports go last, so
      // the pins' rows stay where they were.
      if (g.hasPanel() && opt.controlAnchor) {
        for (Port& q : c.inputs)
          if (q.param)
            if (const std::optional<LayoutOptions::Anchor> a = opt.controlAnchor(g, q.name)) {
              q.anchored = true;
              q.ax = a->x;
              q.ay = a->y;
              q.aclear = a->clear;
            }
        // TX.cable-look (the user: the notes "should connect to the frequency component of the phase accumulator, as
        // its supposed to be just adding to the frequency"): the main input lands on the control its signal is added to
        // inside (addedControl), as that control's own wires do. Visual only: the wire still enters the main input.
        if (!cd.addedMade) {
          cd.addedMade = true;
          cd.added = addedControl(g, t, c);
        }
        if (const std::string& key = cd.added; !key.empty())
          if (const std::optional<LayoutOptions::Anchor> a = opt.controlAnchor(g, key)) {
            Port& q = c.inputs[static_cast<size_t>(c.mainIn)];
            q.anchored = true;
            q.ax = a->x;
            q.ay = a->y;
            q.aclear = a->clear;
            q.anchorKey = key;
          }
      }
      // MX.4: its panel's jacks carry their ports' pins. Anchored ports and jacks go last (no pin rows), so the pins' rows
      // stay where they were.
      if (g.hasPanel()) {
        panelJacks(g, c);
        const std::string mainName = c.inputs[static_cast<size_t>(c.mainIn)].name;
        std::stable_partition(c.inputs.begin(), c.inputs.end(), [](const Port& q) { return !q.anchored && !q.jack; });
        c.mainIn = c.input(mainName);
      }
      c.pinTop = 0.0f;
      sizeBlock(c, m::kClosedGroupW);
      c.h = roundUp4(std::max(c.h, m::kClosedGroupH));
      if (!g.hasPanel() && inArea == 0) c.h += doc::kStripH;  // BR22.B
      if (g.hasPanel()) {  // GU.3: drawn as its panel (at the panel's size; its pins on the edges)
        c.mini.clear();
        c.miniWires.clear();
        // BR21.B: with the strip, as its face draws it (made once per panel / Mix block: panelBlock keys on its address)
        DocDerived::PanelGeo& geo = derived->panelGeo[g.id.value];
        const doc::Device* mix = derived->devices->mixBlock(g.id);
        const doc::DeviceId mixId = mix != nullptr ? mix->id : doc::DeviceId{};
        const bool round = doc::roundFace(*g.panel, &t.devices);
        if (round) {
          geo.face = g.panel;  // (no strip)
          geo.faceOf = nullptr;
        } else if (!geo.face || geo.faceOf != g.panel || geo.faceMix != mixId || geo.facePreset != doc::stripPresetOf(g)) {
          geo.facePreset = doc::stripPresetOf(g);
          geo.face = std::make_shared<const doc::Panel>(doc::withStrip(*g.panel, g.id, mixId, false, geo.facePreset));  // (an offered Mix bar moves nothing)
          geo.faceOf = g.panel;
          geo.faceMix = mixId;
        }
        const std::shared_ptr<const doc::Panel> face = geo.face;
        panelBlock(c, *face, g.id, &t.devices);
      }
      c.circuit = area != nullptr;
      const uint32_t ci = addNode(scaled(std::move(c)));
      if (!g.hasPanel()) addStrip(ci, g);
      if (area != nullptr) areaContents(ci, band, g, t, tp, *area, members, shown, left);
      return ci;
    }
    // Opened: the capsule first, then In, the members (a nested group recursively: its capsule and contents), Out.
    // BR.patch-io: the capsule has the closed block's ports (the connections crossing its frame), each a socket on its
    // frame (layout(): frameSockets); its terminals the same sockets' inner sides.
    {
      const DocDerived::Closed& cd = crossings(g, t);
      c.inputs.insert(c.inputs.end(), cd.ins.begin(), cd.ins.end());
      c.outputs.insert(c.outputs.end(), cd.outs.begin(), cd.outs.end());
    }
    const uint32_t ci = addNode(Node{});
    const size_t capIndex = capsules.size();
    capsules.emplace_back();
    capsules[capIndex].node = ci;
    std::vector<uint32_t> kids;
    kids.reserve(members.size() + 2);  // SW.P3
    capsules[capIndex].rel.reserve(members.size() + 2);
    {
      Node in = terminal(true);
      for (size_t k = 1; k < c.inputs.size(); ++k) in.outputs.push_back({c.inputs[k].name, ""});
      kids.push_back(addNode(std::move(in)));
    }
    for (const doc::Device* d : members)
      kids.push_back(doc::isGroupDevice(*d) ? groupNode(band, *d, t, tp) : addNode(scaled(deviceNode(band, *d, tp))));
    {
      Node o = terminal(false);
      for (size_t k = 1; k < c.outputs.size(); ++k) o.inputs.push_back({c.outputs[k].name, ""});
      kids.push_back(addNode(std::move(o)));
    }
    std::vector<graph::Point2> rel;
    circuitLayout(g, t, kids, c, rel);  // GU.5b: a circuit, not a row
    out.nodes[ci] = std::move(c);
    Node& cn = out.nodes[ci];
    cn.members.reserve(kids.size());
    for (size_t i = 0; i < kids.size(); ++i) {
      out.nodes[kids[i]].capsule = ci;
      capsules[capIndex].rel.push_back({kids[i], rel[i]});
      if (i == 0) cn.groupIn = kids[i];
      else if (i + 1 == kids.size()) cn.groupOut = kids[i];
      else cn.members.push_back(kids[i]);
    }
    // BR.H: the frame's margins round its members (the frame fits them wherever their places put them: layout()): the
    // title strip and the pad, and at the sides its terminals' column. BR22.C: the same whatever is wired — they were
    // read off the layouter's columns, which a cable inside changes, so drawing one widened the frame and pushed the
    // members (and the neighbours) away from the pointer between two cables.
    cn.fitL = cn.fitR = m::kCapsulePad + m::kTerminalW + m::kTerminalGap;
    cn.fitT = m::kCapsuleTitle + m::kCapsulePad;
    cn.fitB = m::kCapsulePad;
    {  // (its members start at that margin, so the frame starts where its slot does)
      float x0 = 1e30f, x1 = -1e30f;
      for (size_t i = 1; i + 1 < kids.size(); ++i) {
        const float x = capsules[capIndex].rel[i].second.x;
        x0 = std::min(x0, x), x1 = std::max(x1, x + out.nodes[kids[i]].w);
      }
      if (x0 <= x1) {
        for (size_t i = 1; i + 1 < kids.size(); ++i) capsules[capIndex].rel[i].second.x += cn.fitL - x0;
        cn.w = roundUp4(cn.fitL + (x1 - x0) + cn.fitR);
      }
    }
    // BR22.B: room for the strip under the members.
    cn.fitB += doc::kStripH;
    cn.h += doc::kStripH;
    // BR.H: each member at its place in the group (kept whatever the layouter does now: wires, blocks added or removed,
    // sizes); one without a place there gets the layouter's, and the view stores it (ModelCache::placed).
    for (size_t i = 1; i + 1 < kids.size(); ++i) {
      graph::Point2& r = capsules[capIndex].rel[i].second;
      const doc::DeviceId d = out.nodes[kids[i]].device;
      if (const std::optional<graph::Point2> at = placeIn(d, g.id)) r = *at;
      else if (opt.layoutCache != nullptr) opt.layoutCache->placed.push_back({d.value, g.id.value, r.x, r.y, false, out.nodes[kids[i]].w, out.nodes[kids[i]].h});
    }
    // BR.H: its SLOT — its chain pins' row (where a band's spine holds it, so where its places are) and its size (what
    // the blocks after it on its band's path make room for) — as when its blocks got their places: the layouter's
    // row for its In terminal and its extent change with every re-layout (a block added, a cable), and moved the
    // capsule with every place in it, or the blocks after it. The view stores it with them (a Placed with `pin`).
    if (const doc::PatchNudge* gn = nudgeEntry(g.id.value);
        gn != nullptr && gn->pinTop > 0.0f && gn->slotW > 0.0f && gn->slotH > 0.0f && std::isfinite(gn->pinTop + gn->slotW + gn->slotH)) {
      cn.pinTop = gn->pinTop;
      cn.w = gn->slotW;
      cn.h = gn->slotH;
    } else if (opt.layoutCache != nullptr) {
      opt.layoutCache->placed.push_back({g.id.value, g.id.value, cn.pinTop, 0.0f, true, cn.w, cn.h});
    }
    {  // BR22.C: members under the row of its chain pins: room for the cable along it (by the stored places, as the margins)
      float top = 1e30f;
      for (size_t i = 1; i + 1 < kids.size(); ++i) top = std::min(top, capsules[capIndex].rel[i].second.y);
      if (top < 1e29f) cn.fitT += std::clamp(top - cn.pinTop, 0.0f, 2.0f * m::kPinPitch);
    }
    // bug-spawn-resize: the members at their stored scales now, in place (the circuit was laid out at their own sizes).
    for (const uint32_t k : cn.members) applyScale(out.nodes[k]);
    if (const float k = storedScale(g.id); k != 1.0f) scaleCapsule(ci, k);  // TX.group-resize
    addStrip(ci, g);
    return ci;
  }

  Node mixerNode(uint32_t band, const doc::Track& t, bool lowered) {
    Node n;
    n.kind = NodeKind::Mixer;
    n.band = band;
    n.title = "Mixer";
    n.inputs.push_back({"in", ""});
    n.outputs.push_back({"out", ""});
    if (lowered) {
      const uint32_t gt = graphIndex.at(t.id.value);
      std::vector<std::pair<size_t, std::string>> sends;  // (return index, port)
      for (const graph::ProjectWire& gw : low.graph.wires) {
        if (gw.kind != graph::WireKind::Audio || gw.from.track != gt) continue;
        if (gw.from.port != "post" && gw.from.port != "pre") continue;
        if (gw.to.port.empty() || gw.to.port[0] != 's') continue;  // RT.2: a mixer out onto an Audio In (no send)
        const doc::TrackId ret = low.trackIds[gw.to.track];
        const auto ri = returnIndex.find(ret.value);
        sends.emplace_back(ri == returnIndex.end() ? 0 : ri->second, "s" + std::to_string(ret.value));
      }
      std::sort(sends.begin(), sends.end());
      for (const auto& [ri, port] : sends) n.outputs.push_back({port, sendLetter(ri)});
    }
    const bool expanded = std::find(opt.expandedMixers.begin(), opt.expandedMixers.end(), t.id) != opt.expandedMixers.end();
    const size_t sends = n.outputs.size() - 1;
    n.w = expanded ? m::kMixerWideW : m::kMixerW;  // TX.mixer-look: expanded, longer send faders and their levels
    n.h = sends == 0 ? m::kMixerH : roundUp4(m::kMixerSendTop + m::kPinPitch * static_cast<float>(sends - 1) + 9.0f);
    n.expanded = expanded;
    // TL.4: its scale (the default 2×, times the track's stored factor), the whole face in proportion. bug-spawn-resize:
    // laid out at the default, the factor applied in place afterwards (Node::pendingScale), as for a block.
    const float k0 = std::clamp(mixerScale(), doc::kMinPatchScale, doc::kMaxPatchScale);
    float k = k0;
    if (const doc::PatchNudge* e = nudgeEntry(t.id.value); e != nullptr && std::isfinite(e->scale)) k *= e->scale;
    k = std::clamp(k, doc::kMinPatchScale, doc::kMaxPatchScale);
    n.scale = k0;
    n.w *= k0;
    n.h *= k0;
    n.pendingScale = k / k0;
    return n;
  }

  void buildBand(const doc::Track& t, uint16_t depth, int32_t parent, bool parentActive) {
    Band b;
    b.track = t.id;
    b.kind = t.kind;
    b.name = t.name;
    b.colour = t.colour.rgb;
    b.depth = depth;
    b.parent = parent;
    b.active = t.active && parentActive;
    b.muted = t.mixer.mute;
    const auto gi = graphIndex.find(t.id.value);
    if (gi != graphIndex.end()) {
      b.graphTrack = gi->second;
      b.role = low.graph.tracks[gi->second].role;
    }
    const auto bi = static_cast<uint32_t>(out.bands.size());
    out.bands.push_back(b);
    const graph::Patch* tp = b.graphTrack != kNone ? low.graph.tracks[b.graphTrack].patch : nullptr;
    const bool lowered = tp != nullptr;

    Band& band = out.bands[bi];
    // TL.1: the band's lane (its height and whether its circuit is folded: view state, by track id). A scoped model (a
    // group's panel, the free rack) has no lanes; BR.input-port (user 2026-11-13: "groups in the circuit view shouldnt
    // have 'timelines'") nor has a group: its members' buses into its input socket are what feeds it.
    if (lanes()) {
      band.laneH = t.kind == doc::TrackKind::Group ? 0.0f : m::kLaneH;
      if (const doc::PatchNudge* e = nudgeEntry(t.id.value)) {
        if (e->laneH > 0.0f && band.laneH > 0.0f) band.laneH = roundUp4(std::clamp(e->laneH, std::max(doc::kMinPatchLaneH, m::kLaneMinH), doc::kMaxPatchLaneH));
        band.folded = lanes() && e->folded;  // (CI.1: a scoped view shows its group whatever the project view folds)
      }
      if (opt.subLanes != nullptr && band.laneH > 0.0f)  // TL.2: its automation sub-lanes under the lane
        if (const auto it = opt.subLanes->find(t.id.value); it != opt.subLanes->end()) band.subH = std::max(0.0f, it->second);
    }
    if (t.kind == doc::TrackKind::Midi) {
      // TL.1: the track's note source is its lane (the node's rect is the strip: layout()); its notes and (TMM.10-fix2)
      // its note outputs, each a wire source (as a device's export) onto any device param.
      Node s;
      s.kind = trackNodes() ? NodeKind::Track : NodeKind::Lane;  // IS.4
      s.band = bi;
      s.title = "Notes";
      s.outputs.push_back({"notes", ""});
      for (const doc::NoteOutput& o : doc::kNoteOutputs) s.outputs.push_back({std::string(o.port), std::string(o.pin)});
      if (trackNodes()) shapeTrackNode(s, t.kind);
      band.source = addNode(std::move(s));
    } else if (t.kind == doc::TrackKind::Audio) {  // T5.3: the clip player (graph: clipPlayer → its chain)
      Node s;
      s.kind = trackNodes() ? NodeKind::Track : NodeKind::Lane;
      s.band = bi;
      s.title = "Audio";
      s.outputs.push_back({"out", ""});
      if (trackNodes()) shapeTrackNode(s, t.kind);
      band.source = addNode(std::move(s));
    } else {
      Node s;
      s.kind = NodeKind::Sum;
      s.band = bi;
      s.title = "\xCE\xA3";  // Σ
      s.inputs.push_back({"in", ""});
      s.outputs.push_back({"out", ""});
      s.w = m::kSumW;
      s.h = m::kSumH;
      out.bands[bi].source = addNode(std::move(s));
    }
    // BR.patch-io: its input socket on its left edge — a summing band's bus input, an audio track's input (BR.input-port:
    // every audio track's — its lane's clips and its recording input enter there), a MIDI track's notes (BR22.B: the jack
    // its note cables come from). Not in a scoped model (no bands).
    if (whole()) {
      if (lanes()) {
        Node s;
        s.kind = NodeKind::Input;
        s.band = bi;
        s.title = "In";
        s.outputs.push_back({"in", ""});
        out.bands[bi].input = addNode(std::move(s));
      }
      // RT.3: an audio track's Audio In terminal (over its lane's top-left; placeLanes), its source chip as its label.
      if (t.kind == doc::TrackKind::Audio) {
        if (!derived->audioIns) derived->audioIns.emplace(p);
        const doc::AudioFrom from = doc::audioFromOf(p, t, derived->audioIns->of(t.id));
        Node s;
        s.kind = NodeKind::AudioIn;
        s.band = bi;
        s.title = std::string(kAudioInLabel);
        Port in{"audio in", ""};
        if (from.kind == doc::AudioFromKind::None) in.label = "No Input";
        else if (from.kind == doc::AudioFromKind::Ext) in.label = "Ext. In " + audio_from::extChannels(from.ext);
        in.y = kLaneChipH * 0.5f;
        s.inputs.push_back(std::move(in));
        s.h = kLaneChipH;
        s.w = audioInChipW(s.inputs[0].label);
        if (trackNodes()) s.w -= s.inputs[0].label.empty() ? 0.0f : audioInLabelW() - kAudioInPad;  // IS.4: the source alone
        out.bands[bi].audioIn = addNode(std::move(s));
      }
      // BR.tuning-block: a MIDI track's tuning block (a view of its tuning: no device, BR22.B: no sockets), closed or
      // opened to its wheel.
      if (t.kind == doc::TrackKind::Midi) {
        bool open = false, wheel = false;
        if (const doc::PatchNudge* e = nudgeEntry(t.id.value)) {
          open = e->tuningOpen;
          wheel = open && e->tuningWheel;  // BR.tuning-outside: the full wheel, the chart left of the circle
        }
        Node s;
        s.kind = NodeKind::Tuning;
        s.band = bi;
        s.title = "Tuning";
        s.expanded = open;
        s.w = open ? m::kTuningOpenW + (wheel ? m::kTuningWheelW : 0.0f) : m::kTuningW;
        s.h = open ? m::kTuningOpenH : m::kTuningH;
        out.bands[bi].tuning = addNode(std::move(s));
      }
      // GL.2: a MIDI or audio track's groove block (a view of its groove: no device, no sockets), closed or opened.
      if (t.kind == doc::TrackKind::Midi || t.kind == doc::TrackKind::Audio) {
        bool open = false;
        if (const doc::PatchNudge* e = nudgeEntry(t.id.value)) open = e->grooveOpen;
        Node s;
        s.kind = NodeKind::Groove;
        s.band = bi;
        s.title = "Groove";
        s.expanded = open;
        s.w = open ? m::kGrooveOpenW : m::kGrooveW;
        s.h = open ? m::kGrooveOpenH : m::kGrooveH;
        out.bands[bi].groove = addNode(std::move(s));
      }
    }
    DocDerived::PerTrack& td = derived->tracks[t.id.value];
    if (!td.made) {  // PF.2: once per document (DocDerived)
      td.made = true;
      td.of = &t;
      if (!derived->mainLinks) derived->mainLinks.emplace(p);
      td.path = doc::mainPath(t, *derived->mainLinks);
      // (Only a meta block, a group or (AP.2) a note device reads its stage: a track without one skips the walk.)
      if (std::any_of(t.devices.begin(), t.devices.end(), [](const doc::DevicePtr& d) {
            return doc::isMetaDevice(*d) || doc::isGroupDevice(*d) || doc::isNoteDevice(*d);
          }))
        td.stages = doc::trackStages(p, t, td.path);
      td.racks = doc::findRacks(p, t, derived->contexts);
      td.top = doc::topLevelBlocks(t);
    }
    const doc::MainPath& path = td.path;
    bandStages = &td.stages;
    for (const doc::Device* d : td.top) {  // TX.groups: a member is drawn inside its group's capsule (or, closed, is part of its block)
      if (doc::isGroupDevice(*d)) {
        out.bands[bi].devices.push_back(groupNode(bi, *d, t, tp));
        continue;
      }
      const uint32_t n = addNode(scaled(deviceNode(bi, *d, tp)));
      out.bands[bi].devices.push_back(n);
    }
    for (const uint32_t n : out.bands[bi].devices) out.nodes[n].offPath = !path.contains(out.nodes[n].device);  // TX.all-free
    // GU.9: the track-level racks: their chains off the path stack under the one on it; their macros and selector stay
    // on the free row (blocks wired into the chains) but belong to the rack (the Device view's free rack leaves them out).
    for (const doc::RackInfo& r : td.racks) {
      if (r.parent.valid()) continue;
      uint32_t anchor = kNone;
      std::vector<uint32_t> rest;
      for (const doc::RackChain& c : r.chains)
        for (const uint32_t n : out.bands[bi].devices)
          if (out.nodes[n].device == c.id) {
            out.nodes[n].rack = true;
            if (anchor == kNone && path.contains(c.id)) anchor = n;
            else rest.push_back(n);
          }
      for (const uint32_t n : out.bands[bi].devices) {
        const doc::DeviceId d = out.nodes[n].device;
        if (d == r.selector || std::any_of(r.macros.begin(), r.macros.end(), [&](const doc::RackMacro& m) { return m.block == d; }))
          out.nodes[n].rack = true;
      }
      if (anchor == kNone) continue;
      uint32_t under = anchor;
      for (const uint32_t n : rest) {
        out.nodes[n].offPath = false;
        stackUnder[n] = under;
        stackOrder.push_back(n);
        under = n;
      }
    }
    out.bands[bi].mixer = addNode(mixerNode(bi, t, lowered));
    if (t.kind == doc::TrackKind::Master) {
      Node o;
      o.kind = NodeKind::Output;
      o.band = bi;
      o.title = "Out";
      o.inputs.push_back({"in", ""});
      o.w = 56.0f;
      o.h = 16.0f;
      out.bands[bi].output = addNode(std::move(o));
      out.master = bi;
    }
    if (t.kind == doc::TrackKind::Group) {
      for (const doc::TrackPtr& c : t.children) buildBand(*c, static_cast<uint16_t>(depth + 1), static_cast<int32_t>(bi), b.active);
      if (out.bands.size() > bi + 1) out.bands[bi].lastMember = static_cast<uint32_t>(out.bands.size() - 1);
    }
  }

  // ---- edges ----------------------------------------------------------------------------------------------------

  void addEdge(EdgeKind k, uint32_t from, int32_t fromPort, uint32_t to, int32_t toPort, Edge proto = {}) {
    if (from == kNone || to == kNone || fromPort < 0 || toPort < 0) return;
    proto.kind = k;
    proto.from = from;
    proto.fromPort = static_cast<uint32_t>(fromPort);
    proto.to = to;
    proto.toPort = static_cast<uint32_t>(toPort);
    out.edges.push_back(std::move(proto));
  }

  // TX.all-free: the master's mixer into Out (the only edge that is no document wire).
  void outputEdge(uint32_t bi) {
    const Band& b = out.bands[bi];
    if (b.output != kNone) addEdge(EdgeKind::Chain, b.mixer, 0, b.output, 0);
  }

  void graphEdges() {
    std::unordered_map<uint32_t, uint32_t> bandOfGraph;  // graph track → band
    for (uint32_t i = 0; i < out.bands.size(); ++i)
      if (out.bands[i].graphTrack != kNone) bandOfGraph[out.bands[i].graphTrack] = i;
    if (out.partial) {  // CV.2: what is cabled with a track that is not shown
      auto shownOf = [&](uint32_t t) {
        const auto it = bandOfGraph.find(t);
        return it == bandOfGraph.end() ? kNone : it->second;
      };
      for (const graph::ProjectWire& gw : low.graph.wires) {
        const uint32_t fb = shownOf(gw.from.track), tb = shownOf(gw.to.track);
        if ((fb == kNone) == (tb == kNone)) continue;
        if (gw.kind == graph::WireKind::Audio && (gw.from.port == "pre" || gw.from.port == "post" || gw.to.port == "in")) continue;
        const uint32_t hidden = fb == kNone ? gw.from.track : gw.to.track;
        Band& b = out.bands[fb == kNone ? tb : fb];
        const doc::TrackId id{low.graph.tracks[hidden].id};
        const auto ti = trackById.find(id.value);
        if (id == b.track || ti == trackById.end() || std::find(b.linked.begin(), b.linked.end(), id) != b.linked.end()) continue;
        b.linked.push_back(id);
        b.linkedNames += (b.linkedNames.empty() ? "" : ", ") + ti->second->name;
      }
    }
    std::unordered_set<uint64_t> delayed;
    for (const doc::DelayedSend& d : low.delayedSends) delayed.insert((uint64_t{d.from.value} << 32) | d.to.value);
    for (uint32_t gi = 0; gi < low.graph.wires.size(); ++gi) {
      const graph::ProjectWire& gw = low.graph.wires[gi];
      if (gw.kind != graph::WireKind::Audio) continue;  // modulation, sidechains (DY.2): from the document's wires below
      const auto fb = bandOfGraph.find(gw.from.track), tb = bandOfGraph.find(gw.to.track);
      if (fb == bandOfGraph.end() || tb == bandOfGraph.end()) continue;
      const Band& from = out.bands[fb->second];
      const Band& to = out.bands[tb->second];
      Edge e;
      e.graphWire = gi;
      e.drawnTo = to.input;  // BR.patch-io: the bus ends on the band's input socket
      if (gw.from.port == "out" && gw.to.port == "in") {
        addEdge(EdgeKind::Route, from.mixer, 0, to.source, out.nodes[to.source].input("in"), e);
      } else if ((gw.from.port == "post" || gw.from.port == "pre") && gw.to.port.size() > 1 && gw.to.port[0] == 's') {
        e.pre = gw.from.port == "pre";
        float level = doc::kMinVolumeDb;
        if (const auto ti = trackById.find(from.track.value); ti != trackById.end())
          for (const doc::Send& s : ti->second->mixer.sends)
            if (s.target == to.track) level = s.levelDb;
        e.silent = !(level > doc::kMinVolumeDb);
        e.delayed = delayed.count((uint64_t{from.track.value} << 32) | to.track.value) != 0;
        addEdge(EdgeKind::Send, from.mixer, out.nodes[from.mixer].output("s" + std::to_string(to.track.value)), to.source,
                out.nodes[to.source].input("in"), e);
      }
    }
    // TX.all-free: every document wire is a cable (the main path's links included): from a device's port (kMainPort: its
    // main output), a track's source (kMainPort: its own signal — notes, clips, its sum —, else a note output) into a
    // device's param or input (kMainPort: its main input) or a track's mixer.
    // The node of each device (ProjectPatch::nodeOf's answer, once: every wire looks up both its ends).
    // SW.P3: sorted (id, index) tables, the first entry of an id winning (as try_emplace did): one allocation each
    // where a hash map made one per entry (~2k devices with the expanded modules' members).
    using IdIndex = std::pair<uint32_t, uint32_t>;
    auto table = [](std::vector<IdIndex>& v) {
      std::stable_sort(v.begin(), v.end(), [](const IdIndex& x, const IdIndex& y) { return x.first < y.first; });
    };
    auto lookup = [](const std::vector<IdIndex>& v, uint32_t id) {
      const auto it = std::lower_bound(v.begin(), v.end(), id, [](const IdIndex& x, uint32_t k) { return x.first < k; });
      return it != v.end() && it->first == id ? it->second : kNone;
    };
    // The devices' nodes, the first entry of an id winning: indexed by device id where the ids are dense enough (one
    // table, a load per wire end — every document wire is looked up, most of them inside closed groups), else sorted.
    std::vector<uint32_t> nodeOfDense;
    std::vector<IdIndex> nodeOfSorted;
    {
      uint32_t maxId = 0;
      size_t count = 0;
      for (const Node& n : out.nodes) {
        if (n.kind == NodeKind::Device) maxId = std::max(maxId, n.device.value), ++count;
        for (const doc::DeviceId d : n.inner) maxId = std::max(maxId, d.value), ++count;
      }
      if (maxId <= 16 * count + 4096) {
        nodeOfDense.assign(static_cast<size_t>(maxId) + 1, kNone);
        for (uint32_t i = 0; i < out.nodes.size(); ++i)
          if (out.nodes[i].kind == NodeKind::Device && nodeOfDense[out.nodes[i].device.value] == kNone)
            nodeOfDense[out.nodes[i].device.value] = i;
        for (uint32_t i = 0; i < out.nodes.size(); ++i)
          for (const doc::DeviceId d : out.nodes[i].inner)
            if (nodeOfDense[d.value] == kNone) nodeOfDense[d.value] = i;
      } else {
        nodeOfSorted.reserve(count);
        for (uint32_t i = 0; i < out.nodes.size(); ++i)
          if (out.nodes[i].kind == NodeKind::Device) nodeOfSorted.emplace_back(out.nodes[i].device.value, i);
        for (uint32_t i = 0; i < out.nodes.size(); ++i)
          for (const doc::DeviceId d : out.nodes[i].inner) nodeOfSorted.emplace_back(d.value, i);
        table(nodeOfSorted);
      }
    }
    auto nodeOf = [&](doc::DeviceId d) {
      if (!nodeOfDense.empty()) return d.value < nodeOfDense.size() ? nodeOfDense[d.value] : kNone;
      return lookup(nodeOfSorted, d.value);
    };
    std::vector<IdIndex> bandOfTrack;
    bandOfTrack.reserve(out.bands.size());
    for (uint32_t i = 0; i < out.bands.size(); ++i) bandOfTrack.emplace_back(out.bands[i].track.value, i);
    table(bandOfTrack);
    auto bandOf = [&](doc::TrackId t) { return lookup(bandOfTrack, t.value); };
    for (const doc::Wire& w : doc::wiresOf(p)) {
      uint32_t a = kNone;
      int32_t fromPort = -1;
      bool fromMidi = false, fromDevice = false, toDevice = false;
      if (w.fromMixerOut()) {  // RT.3: a mixer's out onto an Audio In
        const uint32_t sb = bandOf(w.mixerOut);
        if (sb != kNone && out.bands[sb].mixer != kNone) {
          a = out.bands[sb].mixer;
          fromPort = out.nodes[a].output("out");
        }
      } else if (w.fromNoteSource()) {
        const uint32_t sb = bandOf(w.noteSource);
        if (sb != kNone && out.bands[sb].source != kNone) {
          a = out.bands[sb].source;
          fromMidi = out.bands[sb].kind == doc::TrackKind::Midi;
          fromPort = w.port.empty() ? 0 : out.nodes[a].output(w.port);
        }
      } else {
        a = nodeOf(w.from);
        // MX.11: from a member a circuit area leaves out into what it draws: out of its socket on the area's left edge.
        if (a != kNone && out.nodes[a].circuit && out.nodes[a].device != w.from && out.nodes[a].areaIn != kNone &&
            keyedOutput(out.nodes[out.nodes[a].areaIn], w.from, w.port) >= 0)
          a = out.nodes[a].areaIn;
        // TX.groups: the In terminal of an opened group.
        if (a != kNone && out.nodes[a].group && out.nodes[a].device == w.from && w.port == doc::kGroupInPort && out.nodes[a].groupOpen)
          a = out.nodes[a].groupIn;
        fromDevice = true;  // (its port below, once the wire is known to be drawn)
      }
      uint32_t b = kNone;
      int32_t toPort = -1;
      if (w.toRecordInput()) {  // RT.3: an audio band's Audio In terminal
        const uint32_t tb = bandOf(w.recordInput);
        if (tb != kNone && out.bands[tb].audioIn != kNone) {
          b = out.bands[tb].audioIn;
          toPort = 0;
        }
      } else if (w.toMixer()) {
        const uint32_t tb = bandOf(w.mixer);
        if (tb != kNone && out.bands[tb].mixer != kNone) {
          b = out.bands[tb].mixer;
          toPort = 0;
        }
      } else {
        b = nodeOf(w.to);
        if (b != kNone && out.nodes[b].group && out.nodes[b].device == w.to && w.param == doc::kGroupOutPort && out.nodes[b].groupOpen)
          b = out.nodes[b].groupOut;  // TX.groups: the Out terminal
        // MX.11: into the group's Out from inside its circuit area: onto the socket on the area's right edge.
        else if (b != kNone && out.nodes[b].circuit && out.nodes[b].device == w.to && w.param == doc::kGroupOutPort &&
                 out.nodes[b].areaOut != kNone && a != b)
          b = out.nodes[b].areaOut;
        toDevice = true;
      }
      if (a == kNone || b == kNone) continue;
      // TX.groups: inside a closed group (its miniature draws it). BR.F: not a wire that leaves the group and comes back
      // into it (its output into its own input or a param of a block inside, a block inside into its main input): a
      // feedback loop round the block, drawn as a cable from its output to its input (bug reports 2026-11-13_19-19-00,
      // 23-13-28, 2026-11-19_18-58-20: such a loop played but was not drawn).
      if (a == b && out.nodes[a].group) {
        const doc::DeviceId g = out.nodes[a].device;
        const bool outFrom = !w.fromNoteSource() && w.from == g && w.port != doc::kGroupInPort;
        const bool outTo = !w.toMixer() && w.to == g && w.param != doc::kGroupOutPort;
        if (!outFrom && !outTo) continue;
      }
      // SW.P3: its status and the ports' lookups (a scan of a closed group's "<port>@<id>" ports) only for wires drawn;
      // most of a large project's wires are inside closed groups (skipped above).
      const doc::WireStatus st = statusOf(w.id);
      if (st == doc::WireStatus::Invalid) continue;
      if (fromDevice) fromPort = w.port.empty() && out.nodes[a].device == w.from ? 0 : keyedOutput(out.nodes[a], w.from, w.port);
      if (toDevice)
        toPort = w.param.empty() && out.nodes[b].device == w.to ? out.nodes[b].mainIn : keyedInput(out.nodes[b], w.to, w.param);
      Edge e;
      e.wire = w.id;
      e.status = st;
      // TL.1: a cable from a lane leaves its top edge at the wire's tap (band-local here; world in taps()).
      if (out.nodes[a].kind == NodeKind::Lane && w.tap) {
        e.tapPinned = true;
        e.tapX = *w.tap;
      }
      e.delayed = st == doc::WireStatus::Delayed;
      // BR20.A: a cable from an instrument's In that carries no note signal: its input says so (Port::notesRefused).
      if (st == doc::WireStatus::Inactive && notesRefused(w.id)) {
        e.notesRefused = true;
        if (toPort >= 0 && static_cast<size_t>(toPort) < out.nodes[b].inputs.size())
          out.nodes[b].inputs[static_cast<size_t>(toPort)].notesRefused = true;
      }
      e.voice = (w.fromNoteSource() && fromMidi) || out.nodes[a].instrument || out.nodes[a].notesOut;
      if (const auto it = modGraphWire.find(w.id.value); it != modGraphWire.end()) e.graphWire = it->second;
      e.input = toPort >= 0 && ((out.nodes[b].kind != NodeKind::Device && out.nodes[b].kind != NodeKind::Strip) || !out.nodes[b].inputs[static_cast<size_t>(toPort)].param);
      // Its kind (how it is drawn): notes into a main input, an audio path inside the band, or modulation.
      const bool sameBand = out.nodes[a].band == out.nodes[b].band;
      // IG.1-2: inside one opened instrument group its series — In, a member's main output (output 0), into a member's
      // main input or Out — is its path, drawn as a chain; from In (the notes) as a note wire. (Another group's series
      // keeps TX.groups' drawing.)
      const uint32_t cap = out.nodes[a].capsule;
      auto chainInput = [&] {  // into the target meta module's chain input by name (a member taking the notes)
        const doc::Device* d = deviceOf(w.to);
        const meta::Type* t = d != nullptr && doc::isMetaDevice(*d) ? meta::findType(doc::metaDeviceType(*d)) : nullptr;
        const int32_t ci = t != nullptr ? doc::metaChainInput(*d, *t) : -1;
        return ci >= 0 && w.param == t->inputs[static_cast<size_t>(ci)].name;
      };
      const bool series = cap != kNone && cap == out.nodes[b].capsule && out.nodes[cap].instrument && fromPort == 0 &&
                          (out.nodes[b].kind == NodeKind::Terminal || toPort == out.nodes[b].mainIn || chainInput());
      const bool mainFrom = w.port.empty() || series;
      const bool mainTo = w.param.empty() || series;
      EdgeKind k = EdgeKind::Modulation;
      if (w.fromNoteSource() && fromMidi && mainFrom && mainTo) k = EdgeKind::Notes;
      // AP.2: on from a note device; AR.1: by its DECLARED output, so also while no notes reach it (half-wired)
      else if ((out.nodes[a].notesOut || (out.nodes[a].declNotesOut && out.nodes[a].device == w.from && !w.toMixer())) &&
               mainFrom && mainTo)
        k = EdgeKind::Notes;
      else if (series && out.nodes[a].kind == NodeKind::Terminal) k = EdgeKind::Notes;
      else if (sameBand && e.graphWire == kNone && ((mainFrom && mainTo) || w.toMixer() || (w.fromNoteSource() && mainFrom))) k = EdgeKind::Chain;
      if (w.toRecordInput()) {  // RT.3: an audio cable into an Audio In (summed audio: never per voice)
        k = EdgeKind::Modulation;
        e.voice = false;
        e.input = true;
      }
      crossingEdges(k, a, fromPort, b, toPort, w, std::move(e));
    }
    inputEdges();
  }

  // BR.patch-io: a wire from `a` to `b` as edges — one, or across opened groups' frames one per stretch between their
  // sockets (Edge::hops): out of each capsule `a` sits in up to the innermost one holding both ends (into its Out
  // terminal's port for the wire's source, on from the capsule's port of that key), then into each capsule down to `b`'s
  // (into the capsule's port for the wire's target, on from its In terminal's). A socket missing (never: the crossing
  // ports are made from the same wires): one edge, as before.
  void crossingEdges(EdgeKind k, uint32_t a, int32_t fromPort, uint32_t b, int32_t toPort, const doc::Wire& w, Edge e) {
    if (a == kNone || b == kNone || (out.nodes[a].capsule == kNone && out.nodes[b].capsule == kNone)) {
      addEdge(k, a, fromPort, b, toPort, std::move(e));
      return;
    }
    // (MX.11: a circuit area's group is no frame: a wire into a block in it crosses only the opened capsules round it)
    auto chain = [&](uint32_t n, std::vector<uint32_t>& v) {
      uint32_t guard = 0;
      for (uint32_t c = out.nodes[n].capsule; c != kNone && v.size() <= doc::kMaxGroupDepth + 1 && guard++ < 4 * doc::kMaxGroupDepth;
           c = out.nodes[c].capsule)
        if (out.nodes[c].groupOpen) v.push_back(c);
    };
    std::vector<uint32_t>& up = crossUp;  // innermost first (SW.P3: the build's scratch)
    std::vector<uint32_t>& down = crossDown;
    up.clear(), down.clear();
    chain(a, up);
    chain(b, down);
    while (!up.empty() && !down.empty() && up.back() == down.back()) up.pop_back(), down.pop_back();
    std::vector<Piece>& pieces = crossPieces;
    pieces.clear();
    uint32_t at = a;
    int32_t atPort = fromPort;
    bool ok = true;
    for (const uint32_t c : up) {
      const Node& cn = out.nodes[c];
      const int32_t in = cn.groupOut != kNone ? keyedPort(out.nodes[cn.groupOut].inputs, cn, w.from, w.port) : -1,
                    on = keyedOutput(cn, w.from, w.port);
      if (in <= 0 || on <= 0) ok = false;
      pieces.push_back({at, atPort, cn.groupOut, in});
      at = c, atPort = on;
    }
    for (auto it = down.rbegin(); it != down.rend(); ++it) {
      const Node& cn = out.nodes[*it];
      const int32_t in = keyedInput(cn, w.to, w.param),
                    on = cn.groupIn != kNone ? keyedPort(out.nodes[cn.groupIn].outputs, cn, w.to, w.param) : -1;
      if (in <= 0 || on <= 0) ok = false;
      pieces.push_back({at, atPort, *it, in});
      at = cn.groupIn, atPort = on;
    }
    pieces.push_back({at, atPort, b, toPort});
    if (!ok || pieces.size() > 255) {
      addEdge(k, a, fromPort, b, toPort, std::move(e));
      return;
    }
    for (size_t i = 0; i < pieces.size(); ++i) {
      Edge x = e;
      x.hop = static_cast<uint8_t>(i);
      x.hops = static_cast<uint8_t>(pieces.size());
      if (i > 0) x.tapPinned = false, x.tapX = 0.0f;  // (a lane's tap: its first stretch's)
      addEdge(k, pieces[i].from, pieces[i].fromPort, pieces[i].to, pieces[i].toPort, std::move(x));
    }
  }

  // BR.patch-io (user 2026-11-13: "inputting sound, either into an audio track or to the master, should create a long
  // cable that stretches from the very left (the input port) to the very right"): a band's input socket's cables — an
  // audio track's into each block its clips' signal enters the chain by (each chain edge from its lane's `out`: the
  // signal is clips + input, lower.h "Signal flow": Audio); a summing band's into its Σ (the buses end on the socket:
  // route()). BR.input-port (user 2026-11-13: "a fancy cable connects from the audio track into an input port, and that
  // serves as a node that can travel to the mixer"): that lane edge is drawn into the socket (route(): out of the lane's
  // left end, round the band's left edge), so the clips and the recording input share the one long cable. BR22.B (ticket
  // 2026-12-21_22-57-31: "input cables need to come from the leftmost part of the circuit track, NOT the mos circle"): a
  // MIDI track's notes the same — every link of its notes is drawn out of this one jack, whatever number of them.
  void inputEdges() {
    const size_t n = out.edges.size();
    for (const Band& b : out.bands) {
      if (b.input == kNone || b.source == kNone) continue;
      if (out.nodes[b.source].kind == NodeKind::Sum) {
        addEdge(EdgeKind::Chain, b.input, 0, b.source, 0);
        continue;
      }
      for (size_t i = 0; i < n; ++i) {
        Edge& e = out.edges[i];
        if (e.from != b.source || e.fromPort != 0 || (e.kind != EdgeKind::Chain && e.kind != EdgeKind::Notes) || e.hop != 0) continue;
        e.drawnTo = b.input;
        // The cable is that wire's too (a Z, an insert, a Delete or a drag on it acts on the lane's link).
        Edge x;
        x.wire = e.wire;
        x.status = e.status;
        x.typeError = e.typeError;
        x.voice = e.voice;
        const EdgeKind k = e.kind;
        const uint32_t to = e.to, toPort = e.toPort;  // (into a group's frame: to its first stretch's socket)
        addEdge(k, b.input, 0, to, static_cast<int32_t>(toPort), std::move(x));
      }
    }
  }

  // ---- layout ---------------------------------------------------------------------------------------------------

  // TX.all-free: the blocks a band places on its spine — its main path's, in signal order (blocks nobody placed sit
  // where the series was; a nudge puts a block anywhere).
  std::vector<uint32_t> spineBlocks(const Band& b) const {
    std::vector<uint32_t> order;
    const auto it = derived->tracks.find(b.track.value);
    if (it == derived->tracks.end() || !it->second.made) return order;
    for (const doc::Device* d : it->second.path.blocks)
      for (const uint32_t n : b.devices)
        if (out.nodes[n].device == d->id) order.push_back(n);
    return order;
  }

  float placeChain(uint32_t bi, float x) {
    Band& b = out.bands[bi];
    std::vector<uint32_t> order;
    if (b.source != kNone && out.nodes[b.source].kind != NodeKind::Lane) order.push_back(b.source);  // TL.1: a Σ (a lane is no block)
    for (const uint32_t d : spineBlocks(b)) order.push_back(d);
    const float rowX = x;
    for (const uint32_t n : order) {
      out.nodes[n].x = x;
      x += out.nodes[n].w + m::kNodeGap;
    }
    // GU.9: a rack's other chains under its chain on the path, at its x (each under the one before it).
    for (const uint32_t d : b.devices)
      if (const auto it = stackUnder.find(d); it != stackUnder.end()) {
        uint32_t a = it->second;
        for (uint32_t guard = 0; stackUnder.count(a) != 0 && guard < 4096; ++guard) a = stackUnder.at(a);
        out.nodes[d].x = out.nodes[a].x;
      }
    // The blocks off the main path on a row of their own under it, from its first block's place, in list order
    // (layout(): y; a nudge moves them anywhere).
    float fx = order.empty() ? rowX : out.nodes[order.front()].x + out.nodes[order.front()].w + m::kNodeGap;
    if (order.empty() || (b.source != kNone && out.nodes[b.source].kind == NodeKind::Lane)) fx = rowX;  // TL.1: from the band's start
    for (const uint32_t d : b.devices)
      if (out.nodes[d].offPath) {
        out.nodes[d].x = fx;
        fx += out.nodes[d].w + m::kNodeGap;
      }
    // TX.mixer-look: the mixer is the track's output — right of everything else the band holds (its main path and the
    // row under it), at the top (layout(): y); the master's Out after it.
    x = std::max(x, fx);
    const float blocksEnd = std::max(x - m::kNodeGap, rowX);
    x = blocksEnd + m::kMixerRoom;  // BR22.B
    out.nodes[b.mixer].x = x;
    x += out.nodes[b.mixer].w + m::kNodeGap;
    if (b.output != kNone) {
      out.nodes[b.output].x = x;
      x += out.nodes[b.output].w + m::kNodeGap;
    }
    if (column()) return blocksEnd + m::kMixerRoom - 12.0f;  // CI.2: the mixer is in the column (alignMixers)
    return x - m::kNodeGap;
  }

  // The tracks with all that is theirs (not in a scoped model: a group's panel, the free rack).
  bool whole() const noexcept { return !opt.scope.valid() && !opt.freeTrack.valid(); }
  // IS.4: whether a track's notes and clips come from a track node in its row (NodeKind::Track) …
  virtual bool trackNodes() const noexcept { return false; }
  // TL.1: … or from its lane, under the circuit (whose input socket is then on the band's edge).
  bool lanes() const noexcept { return whole() && !trackNodes(); }
  static void shapeTrackNode(Node& n, doc::TrackKind kind) {
    n.w = kTrackNodeW, n.h = kTrackNodeH;
    const std::span<const TrackPin> pins = trackPins(kind);
    for (size_t i = 0; i < n.outputs.size() && i < pins.size(); ++i) n.outputs[i].y = pins[i].y;
  }
  // ProjectPatch::mixerScale.
  virtual float mixerScale() const noexcept { return column() ? m::kColumnMixerScale : m::kMixerScale; }
  bool column() const noexcept { return opt.mixerColumn && lanes(); }  // CI.2

  // ---- IS.1: a LAYOUT is a class on top of this one ------------------------------------------------------------------
  // What there is (bands, nodes, edges, groups' insides) is made here and is the same in all of them; where it stands is the
  // layout's. makeBuilder (layouts.cpp) picks the class by LayoutOptions::layout, once; nothing here asks which one it is.
  //   arrange   after graphEdges. Gives every node its place (x, y; its stored scale: applyScale), every band its rects, lane
  //             and header, what is hidden (Node::folded), the bounds (findBounds). To use: placeChain, spineBlocks,
  //             stackOrder; then placeContents, fitCapsules (frames, sockets), placeAreas, placeStrips, in this order.
  //   route     after orbit (the main ports have settled): Edge::points and net of every edge; `cable` does those that are cables.
  //   fold      last: what is not drawn after all.
  virtual void arrange() = 0;
  virtual void route() = 0;
  virtual void fold() {}
  virtual ~Builder() = default;
  Builder(const Builder&) = delete;
  Builder& operator=(const Builder&) = delete;

  // ---- IS.1: what every layout does with its places, once the blocks and capsules have theirs ----------------------

  // Opened groups' contents at the places their capsules have now.
  void placeContents() {
    // TX.groups: an opened group's contents where its capsule is.
    for (const Capsule& c : capsules)
      for (const auto& [k, r] : c.rel) {
        out.nodes[k].x = out.nodes[c.node].x + r.x;
        out.nodes[k].y = out.nodes[c.node].y + r.y;
      }
  }

  // A capsule's contents move with it (a band nudge, the group's own nudge).
  // GU.2: and a nested capsule's contents with it (any depth).
  void moveKids(uint32_t n, float dx, float dy) {
    if (n == kNone || !out.nodes[n].group || !out.nodes[n].groupOpen) return;  // (most nodes: no work, no allocation)
    std::vector<uint32_t> todo{n};
    while (!todo.empty()) {
      const uint32_t at = todo.back();
      todo.pop_back();
      if (at == kNone || !out.nodes[at].group || !out.nodes[at].groupOpen) continue;
      for (const Capsule& c : capsules)
        if (c.node == at)
          for (const auto& kr : c.rel) {
            out.nodes[kr.first].x += dx;
            out.nodes[kr.first].y += dy;
            todo.push_back(kr.first);
          }
    }
  }

  // After every block has its final place: opened groups' frames and sockets.
  void fitCapsules() {
    // TX.groups: a capsule's frame holds its members wherever their places put them; its terminals stay at its edges
    // and its chain pins at the height they had (pinTop follows its top edge). GU.2: inner capsules first (they come
    // after their parent's in `capsules`), so a parent holds its nested capsules as they have grown. BR.H: the frame
    // FITS its members (their box and the layouter's margins: fitL …), not its slot's box as well — members placed away
    // from where the layouter first put them left that empty part of the frame behind, and it only ever grew.
    for (auto it = capsules.rbegin(); it != capsules.rend(); ++it) {
      const Capsule& c = *it;
      Node& cn = out.nodes[c.node];
      float x0 = cn.x, y0 = cn.y, x1 = cn.x + cn.w, y1 = cn.y + cn.h;
      cn.frameX0 = x0, cn.frameY0 = y0, cn.frameX1 = x1, cn.frameY1 = y1;  // TX.drag-grow
      if (!cn.members.empty()) {
        x0 = y0 = 1e30f, x1 = y1 = -1e30f;
        for (const uint32_t k : cn.members) {
          const Node& mn = out.nodes[k];
          x0 = std::min(x0, mn.x), x1 = std::max(x1, mn.x + mn.w), y0 = std::min(y0, mn.y), y1 = std::max(y1, mn.y + mn.h);
        }
        x0 -= cn.fitL, y0 -= cn.fitT, x1 += cn.fitR, y1 += cn.fitB;
      }
      cn.pinTop += cn.y - y0;
      cn.x = x0, cn.y = y0, cn.w = x1 - x0, cn.h = y1 - y0;
      // (a frame fitted lower than its slot: its chain pins under its title strip at least)
      cn.pinTop = std::clamp(cn.pinTop, m::kCapsuleTitle + 8.0f, std::max(m::kCapsuleTitle + 8.0f, cn.h - 8.0f));
      frameSockets(c.node);
    }
  }

  // ProjectPatch::x0 … y1, last: the strips, the containers, the nodes that show (a route may widen them).
  void findBounds() {
    // Bounds.
    bool any = false;
    auto grow = [&](float x0, float y0, float x1, float y1) {
      if (!any) {
        out.x0 = x0, out.y0 = y0, out.x1 = x1, out.y1 = y1;
        any = true;
        return;
      }
      out.x0 = std::min(out.x0, x0), out.y0 = std::min(out.y0, y0), out.x1 = std::max(out.x1, x1), out.y1 = std::max(out.y1, y1);
    };
    for (const Band& b : out.bands) {
      grow(b.x0, b.y, b.x1, b.y + b.h);
      if (b.kind == doc::TrackKind::Group) grow(b.cx0, b.cy0, b.cx1, b.cy1);
    }
    for (const Node& n : out.nodes)
      if (!n.folded) grow(n.x, n.y - 12.0f, n.x + n.w, n.y + n.h);
  }

  // BR.patch-io: opened capsule `ci`'s frame sockets — its terminals become strips on its frame's edges (In: the left,
  // Out: the right; as tall as the frame) and every port of the capsule and of its terminals gets its row (Port::y): the
  // main In / Out on the capsule's spine (pinTop), each crossing connection's socket level with the pin it leads to
  // inside (the block or nested frame its inner cable reaches), so the inner cables run across without crossing each
  // other; at least kSocketPitch apart, within the frame under its title strip. After the capsule has its final rect and
  // its nested capsules their sockets (inner first).
  void frameSockets(uint32_t ci) {
    Node& cn = out.nodes[ci];
    if (cn.groupIn == kNone || cn.groupOut == kNone) return;
    for (const uint32_t t : {cn.groupIn, cn.groupOut}) {
      Node& k = out.nodes[t];
      k.x = t == cn.groupIn ? cn.x : cn.x + cn.w;
      k.y = cn.y;
      k.w = 0.0f;
      k.h = cn.h;
    }
    const float lo = m::kCapsuleTitle + 8.0f, hi = std::max(lo, cn.h - 8.0f);
    for (int side = 0; side < 2; ++side) {
      const bool in = side == 0;
      const uint32_t term = in ? cn.groupIn : cn.groupOut;
      std::vector<Port>& ports = in ? cn.inputs : cn.outputs;
      const size_t n = ports.size();
      // Where each crossing's inner cable lands (node-relative): its other end's pin, from the stretch on the terminal.
      std::vector<std::pair<float, size_t>> want;
      for (size_t k = 1; k < n; ++k) {
        float y = (lo + hi) * 0.5f;
        for (const Edge& e : out.edges) {
          if (in && e.from == term && e.fromPort == k) y = inPin(out.nodes[e.to], e.toPort).y - cn.y;
          else if (!in && e.to == term && e.toPort == k) y = outPin(out.nodes[e.from], e.fromPort).y - cn.y;
          else continue;
          break;
        }
        want.emplace_back(std::clamp(y, lo, hi), k);
      }
      std::stable_sort(want.begin(), want.end());
      const float main = std::clamp(cn.pinTop, lo, hi);
      // Fewer rows than the frame holds at kSocketPitch: closer (never under 8).
      const float pitch = std::clamp((hi - lo) / static_cast<float>(std::max<size_t>(n, 2) - 1), 8.0f, m::kSocketPitch);
      std::vector<float> rows(n, main);
      // Above the main socket (nearest first, upward), then below it (downward); what does not fit above goes below.
      std::vector<std::pair<float, size_t>> below;
      float prev = main;
      for (auto it = std::lower_bound(want.begin(), want.end(), std::make_pair(main, size_t{0})); it != want.begin();) {
        --it;
        const float y = std::min(it->first, prev - pitch);
        if (y < lo - 0.01f) {
          below.insert(below.begin(), *it);
          continue;
        }
        rows[it->second] = prev = y;
      }
      std::vector<std::pair<float, size_t>> rest(std::lower_bound(want.begin(), want.end(), std::make_pair(main, size_t{0})), want.end());
      below.insert(below.end(), rest.begin(), rest.end());
      prev = main;
      for (const auto& [y, k] : below) rows[k] = prev = std::max(y, prev + pitch);
      for (size_t k = 0; k < n; ++k) {
        ports[k].y = rows[k];
        std::vector<Port>& mirror = in ? out.nodes[term].outputs : out.nodes[term].inputs;
        if (k < mirror.size()) mirror[k].y = rows[k];
      }
    }
  }

  // BR22.B (ticket 2026-12-21_22-26-09: an Envelope Follower's sidechain from a folded kick track showed nothing): where a
  // cable from or to a block hidden in a folded band meets that band — its left edge, at its middle.
  graph::Point2 foldPoint(const Node& n) const {
    const Band& b = out.bands[n.band];
    return {b.x0, std::round(b.y + b.h * 0.5f)};
  }

  // ---- routes ---------------------------------------------------------------------------------------------------

  graph::Point2 outPin(const Node& n, uint32_t i) const { return outPortPoint(n, i); }  // TX.orbit-ports
  graph::Point2 inPin(const Node& n, uint32_t i) const { return inPortPoint(n, i); }

  // ---- TX.orbit-ports: orbiting main ports (pq/views/circuit/orbit.h) ----------------------------------------------

  // A closed device block's outline: its face's shape (circle or rounded rect, at its scale), a panel's rect, or the
  // plain block's body (inside its 8-unit pin margins).
  std::vector<std::pair<const meta::Type*, FaceShape>> shapes;  // faceShape per type (a registry lookup each, else)
  circuit::Outline outlineOf(const Node& n) {
    circuit::Outline o;
    const float k = n.scale;
    if (n.face != nullptr) {
      FaceShape fs;
      bool known = false;
      for (const auto& [t, sh] : shapes)
        if (t == n.face) fs = sh, known = true;
      if (!known) shapes.emplace_back(n.face, fs = faceShape(*n.face));
      if (fs.round) {
        o.round = true;
        o.cx = n.x + fs.centre.x * k, o.cy = n.y + fs.centre.y * k, o.r = fs.radius * k, o.ry = fs.ry * k;
        return o;
      }
      const ui::Vec2 sz = faceSize(*n.face);
      o.x0 = n.x, o.y0 = n.y, o.x1 = n.x + sz.x * k, o.y1 = n.y + sz.y * k, o.corner = fs.radius * k;
      return o;
    }
    if (n.groupPanel && n.panelRound) {  // GU.5b: a round panel (the VCA's dial, the Phase Accumulator's body)
      o.round = true;
      o.cx = n.x + n.roundX * k, o.cy = n.y + n.roundY * k, o.r = n.roundR * k, o.ry = n.roundRY * k;
      return o;
    }
    if (n.groupPanel) {  // GU.3: a group drawn as its panel; AP.9: a device type's too
      o.x0 = n.x, o.y0 = n.y, o.x1 = n.x + n.w, o.y1 = n.y + n.h;
      o.corner = panel::GroupPanelFace::kCorner * k;
      return o;
    }
    const float in = std::min(8.0f, n.w * 0.25f);
    o.x0 = n.x + in, o.y0 = n.y, o.x1 = n.x + n.w - in, o.y1 = n.y + n.h, o.corner = 2.0f;
    return o;
  }

  // CB.1: whether edge e (a cable: isCable) is a SIGNAL cable — it does not end on a parameter (a param port, or a port
  // landing on a control): orthogonal; else a modulation cable: the hanging rope.
  bool signalCable(const Edge& e) const {
    const Node& b = out.nodes[e.to];
    const Port* tp = e.toPort < b.inputs.size() ? &b.inputs[e.toPort] : nullptr;
    return tp == nullptr || !(tp->param || tp->anchored);
  }

  // Which ports orbit, and the pinned ones (view state); then each port's angle toward its cables' other ends (an end
  // that orbits too: its block's centre; an anchored control: its centre; any other pin: the pin), with the spacing rule.
  // Whether orbit() gives it orbiting ports; its main input, its main output.
  static bool isRound(const Node& n) noexcept {
    return n.kind == NodeKind::Device && !n.expanded && !(n.group && n.groupOpen) && !n.symbol && !n.folded;
  }
  static bool inOrbits(const Node& n) noexcept {
    return n.mainIn >= 0 && static_cast<size_t>(n.mainIn) < n.inputs.size() && !n.inputs[static_cast<size_t>(n.mainIn)].anchored &&
           !n.inputs[static_cast<size_t>(n.mainIn)].jack;  // MX.4: a jack stays on its panel
  }
  static bool outOrbits(const Node& n) noexcept { return !n.outputs.empty() && !n.outputs[0].jack; }
  void orbit() {
    std::vector<uint32_t> blocks;
    for (uint32_t i = 0; i < out.nodes.size(); ++i) {
      Node& n = out.nodes[i];
      // TX.ports-always: every closed block, wherever it sits (top level or inside an opened group), a value block's knob
      // too — its face or panel draws no jacks, so the canvas draws its main ports. Only an atom block's circuit symbol
      // keeps its pins where the symbol's leads are (the canvas draws them as stubs: visible and hit there).
      if (!isRound(n)) continue;
      n.outline = outlineOf(n);
      if (!n.outline.valid()) continue;
      n.orbitIn.on = inOrbits(n);
      n.orbitOut.on = outOrbits(n);
      if (const doc::PatchNudge* e = nudgeEntry(n.device.value)) {
        n.orbitIn.pinned = e->inPinned;
        n.orbitIn.angle = e->inAngle;
        n.orbitOut.pinned = e->outPinned;
        n.orbitOut.angle = e->outAngle;
      }
      if (n.orbitIn.on || n.orbitOut.on) blocks.push_back(i);
    }
    if (blocks.empty()) return;
    auto anchorOf = [&](uint32_t idx, uint32_t port, bool input, const Edge& e) -> graph::Point2 {
      const Node& m = out.nodes[idx];
      if (m.folded) return foldPoint(m);
      if (m.kind == NodeKind::Lane) return {e.tapX, m.y};  // TL.1: the cable's tap on the lane's top edge
      if (portOrbits(m, port, input)) return m.outline.centre();
      if (input && port < m.inputs.size() && m.inputs[port].anchored) return {m.x + m.inputs[port].ax, m.y + m.inputs[port].ay};
      return input ? inputEntry(m, port) : outPortPoint(m, port);  // (not orbiting: its pin, MX.4 its jack)
    };
    // (port key = node · 2 + 0 input / 1 output, the other end), sorted by key.
    std::vector<std::pair<uint32_t, graph::Point2>> ends;
    // CB.1: a port with a signal (orthogonal) cable keeps its default side — an input left, an output right, so the
    // cable leaves and arrives horizontally; only modulation ropes turn a port toward their other ends (`quiet`: the
    // port keys with a signal cable).
    std::vector<uint32_t> quiet;
    for (const Edge& e : out.edges) {
      if (!isCable(e.kind, out.nodes[e.from].kind) || e.drawnTo != kNone) continue;  // (BR.input-port: a lane's: a trace)
      if (signalCable(e)) {
        if (portOrbits(out.nodes[e.from], e.fromPort, false)) quiet.push_back(e.from * 2 + 1);
        if (portOrbits(out.nodes[e.to], e.toPort, true)) quiet.push_back(e.to * 2);
        continue;
      }
      if (e.from == e.to) {  // BR.F: a loop round one block: its ports turn down (out right, in left), the cable hangs under it
        const Node& m = out.nodes[e.from];
        const graph::Point2 below{m.x + 0.5f * m.w, m.y + 1.5f * m.h};
        if (portOrbits(m, e.fromPort, false)) ends.emplace_back(e.from * 2 + 1, graph::Point2{below.x + 0.5f * m.w, below.y});
        if (portOrbits(m, e.toPort, true)) ends.emplace_back(e.to * 2, graph::Point2{below.x - 0.5f * m.w, below.y});
        continue;
      }
      if (portOrbits(out.nodes[e.from], e.fromPort, false)) ends.emplace_back(e.from * 2 + 1, anchorOf(e.to, e.toPort, true, e));
      if (portOrbits(out.nodes[e.to], e.toPort, true)) ends.emplace_back(e.to * 2, anchorOf(e.from, e.fromPort, false, e));
    }
    if (!quiet.empty()) {
      std::sort(quiet.begin(), quiet.end());
      std::erase_if(ends, [&](const auto& x) { return std::binary_search(quiet.begin(), quiet.end(), x.first); });
    }
    std::stable_sort(ends.begin(), ends.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<graph::Point2> pts(ends.size());
    for (size_t k = 0; k < ends.size(); ++k) pts[k] = ends[k].second;
    std::vector<graph::Point2> fixed;
    for (const uint32_t i : blocks) {
      Node& n = out.nodes[i];
      std::span<const graph::Point2> targets[2];
      for (uint32_t k = 0; k < 2; ++k) {
        const uint32_t key = i * 2 + k;
        const auto lo = std::lower_bound(ends.begin(), ends.end(), key, [](const auto& a, uint32_t v) { return a.first < v; });
        const auto hi = std::upper_bound(lo, ends.end(), key, [](uint32_t v, const auto& a) { return v < a.first; });
        targets[k] = std::span<const graph::Point2>(pts.data() + (lo - ends.begin()), static_cast<size_t>(hi - lo));
      }
      fixed.clear();
      for (size_t k = 0; k < n.inputs.size(); ++k)
        if (!portOrbits(n, k, true) && !n.inputs[k].anchored) fixed.push_back(inputEntry(n, k));
      for (size_t k = n.orbitOut.on ? 1 : 0; k < n.outputs.size(); ++k) fixed.push_back(outPortPoint(n, k));
      const bool on[2] = {n.orbitIn.on, n.orbitOut.on};
      const bool pinned[2] = {n.orbitIn.pinned, n.orbitOut.pinned};
      float angles[2] = {n.orbitIn.angle, n.orbitOut.angle};
      circuit::solveOrbits(n.outline, n.scale, on, pinned, targets, fixed, angles);
      n.orbitIn.angle = angles[0];
      n.orbitOut.angle = angles[1];
      if (n.orbitIn.on) n.orbitIn.at = circuit::orbitPoint(n.outline, angles[0], n.scale);
      if (n.orbitOut.on) n.orbitOut.at = circuit::orbitPoint(n.outline, angles[1], n.scale);
    }
  }

  static void simplify(std::vector<graph::Point2>& pts) {  // (SW.P3: in place — the kept points never pass the read)
    size_t n = 0;
    for (size_t i = 0; i < pts.size(); ++i) {
      const graph::Point2 q = pts[i];
      if (n > 0 && pts[n - 1] == q) continue;
      if (n >= 2) {
        const graph::Point2 a = pts[n - 2], b = pts[n - 1];
        if ((a.x == b.x && b.x == q.x) || (a.y == b.y && b.y == q.y)) {
          pts[n - 1] = q;
          continue;
        }
      }
      pts[n++] = q;
    }
    pts.resize(n);
  }

  // IS.1: the way of edge `k` that is a hanging or an orthogonal cable (Edge::cable), from the start it has to its end `t`.
  void cable(size_t k, graph::Point2 t) {
    Edge& e = out.edges[k];
    const Node& a = out.nodes[e.from];
    const Node& b = out.nodes[e.to];
    std::vector<graph::Point2>& pts = e.points;
    const Port* tp = e.toPort < b.inputs.size() ? &b.inputs[e.toPort] : nullptr;
    pts.push_back(tp != nullptr && tp->anchored && !b.folded ? graph::Point2{b.x + tp->ax, b.y + tp->ay} : t);
    e.net = 1u << 30 | static_cast<uint32_t>(k);
    e.ortho = signalCable(e);  // CB.1
    if (e.ortho) {
      e.dirA = a.folded ? circuit::OrthoDir::Left : a.kind == NodeKind::Lane ? circuit::OrthoDir::Up
               : portOrbits(a, e.fromPort, false) ? circuit::orbitDir(a.outline, a.orbitOut.angle, false) : circuit::OrthoDir::Right;
      e.dirB = portOrbits(b, e.toPort, true) ? circuit::orbitDir(b.outline, b.orbitIn.angle, true) : circuit::OrthoDir::Right;
      if (e.wire.valid())
        if (const doc::Wire* dw = doc::findWire(p, e.wire); dw != nullptr) {
          e.routable = true;
          if (e.hop < dw->route.size()) {
            const doc::WireRoute& r = dw->route[e.hop];
            e.route.off[circuit::kOrthoMid] = r.mid, e.route.off[circuit::kOrthoFirst] = r.first;
            e.route.off[circuit::kOrthoRail] = r.rail, e.route.off[circuit::kOrthoLast] = r.last;
          }
        }
    }
  }

  // CV.2: the band of `t` when it is one of those shown (LayoutOptions::onlyTracks; a group's holds its members'), else
  // of its members that are.
  void buildListed(const doc::Track& t, bool parentActive) {
    if (!out.partial || std::find(opt.onlyTracks.begin(), opt.onlyTracks.end(), t.id) != opt.onlyTracks.end())
      return buildBand(t, 0, -1, parentActive);
    if (t.kind == doc::TrackKind::Group)
      for (const doc::TrackPtr& c : t.children) buildListed(*c, t.active && parentActive);
  }

  void run() {
    ModelCache* mc = opt.layoutCache;
    if (mc != nullptr) ++mc->epoch;
    out.nodes.reserve(derived->nodesHint);
    out.edges.reserve(derived->edgesHint);
    prepare();
    for (int all = opt.onlyTracks.empty() ? 1 : 0; all < 2 && out.bands.empty(); ++all) {
      out.partial = all == 0;  // CV.2
      for (const doc::TrackPtr& t : p.tracks) buildListed(*t, true);
      for (const doc::TrackPtr& r : p.returns) buildListed(*r, true);
      if (p.master) buildListed(*p.master, true);
    }
    for (uint32_t i = 0; i < out.bands.size(); ++i) outputEdge(i);
    graphEdges();
    arrange();  // IS.1: the layout's
    // PF.2: groups gone or closed lose their layouts. CV.2: with tracks left out, a little later — going back and forth
    // between tracks lays none out again (an entry is checked by its key).
    if (ModelCache* c = opt.layoutCache)
      std::erase_if(c->entries, [&, keep = out.partial ? uint64_t{64} : uint64_t{0}](const auto& e) { return c->epoch - e.second.used > keep; });
    orbit();  // TX.orbit-ports: the main ports' places (the routes start there)
    route();
    fold();   // TL.1
    derived->nodesHint = out.nodes.size(), derived->edgesHint = out.edges.size();
    if (rootNode != kNone) pruneRoot();  // MX.18
    else if (opt.scope.valid()) prune();
    else if (opt.freeTrack.valid()) pruneFree();
  }

  // An opened capsule's contents — its terminals, its members and (GU.2) a nested capsule's contents, any depth.
  void contentsOf(uint32_t cap, std::vector<uint32_t>& order) const {
    const Node& c = out.nodes[cap];
    if (c.circuit) {  // MX.11: a circuit area's sockets and blocks (and theirs)
      if (c.areaIn != kNone) order.push_back(c.areaIn);
      for (const uint32_t k : c.areaKids) {
        order.push_back(k);
        contentsOf(k, order);
      }
      if (c.areaOut != kNone) order.push_back(c.areaOut);
      return;
    }
    if (c.strip != kNone) order.push_back(c.strip);
    if (!c.group || !c.groupOpen) return;
    if (c.groupIn != kNone) order.push_back(c.groupIn);
    for (const uint32_t k : c.members) {
      order.push_back(k);
      contentsOf(k, order);
    }
    if (c.groupOut != kNone) order.push_back(c.groupOut);
  }

  // TX.free-rack (LayoutOptions::freeTrack): only the track's free blocks (not group members; a free group's capsule
  // with its terminals and members) and the wires among them; one band without source, mixer or strip, around them.
  void pruneFree() {
    ProjectPatch keep;
    keep.scoped = true;
    const uint32_t b = out.bandOf(opt.freeTrack);
    if (b == kNone) {
      out = std::move(keep);
      return;
    }
    std::vector<uint32_t> order;
    for (uint32_t i = 0; i < out.nodes.size(); ++i) {
      const Node& n = out.nodes[i];
      if (n.band != b || n.kind != NodeKind::Device || !n.offPath || n.rack || n.capsule != kNone) continue;
      order.push_back(i);
      contentsOf(i, order);
    }
    std::sort(order.begin(), order.end());  // model order (a capsule before its contents)
    order.erase(std::unique(order.begin(), order.end()), order.end());
    Band band = out.bands[b];
    band.source = band.mixer = band.output = kNone;
    band.laneX0 = band.laneX1 = band.laneY = band.laneH = band.subH = 0.0f;  // TL.1: no lane in a scoped model
    band.devices.clear();
    band.parent = -1;
    band.lastMember = kNone;
    band.depth = 0;
    std::vector<uint32_t> map(out.nodes.size(), kNone);
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    for (const uint32_t i : order) {
      map[i] = static_cast<uint32_t>(keep.nodes.size());
      const Node& n = out.nodes[i];
      if (keep.nodes.empty()) x0 = n.x, y0 = n.y, x1 = n.x + n.w, y1 = n.y + n.h;
      x0 = std::min(x0, n.x), y0 = std::min(y0, n.y), x1 = std::max(x1, n.x + n.w), y1 = std::max(y1, n.y + n.h);
      keep.nodes.push_back(n);
      keep.nodes.back().band = 0;
    }
    for (Node& n : keep.nodes) {
      if (n.capsule != kNone) n.capsule = map[n.capsule];
      if (n.groupIn != kNone) n.groupIn = map[n.groupIn];
      if (n.groupOut != kNone) n.groupOut = map[n.groupOut];
      if (n.strip != kNone) n.strip = map[n.strip];
      for (uint32_t& k : n.members) k = map[k];
      if (n.areaIn != kNone) n.areaIn = map[n.areaIn];  // MX.11
      if (n.areaOut != kNone) n.areaOut = map[n.areaOut];
      for (uint32_t& k : n.areaKids) k = map[k];
    }
    for (const uint32_t i : order)
      if (out.nodes[i].capsule == kNone) band.devices.push_back(map[i]);
    // The band holds its blocks with a margin (a press on empty space between them is still the rack's band).
    constexpr float kMargin = 24.0f;
    band.x0 = x0 - kMargin, band.x1 = x1 + kMargin, band.y = y0 - kMargin, band.h = (y1 - y0) + 2.0f * kMargin;
    keep.bands.push_back(std::move(band));
    for (const Edge& e : out.edges) {
      if (map[e.from] == kNone || map[e.to] == kNone) continue;
      Edge x = e;
      x.from = map[e.from];
      x.to = map[e.to];
      x.graphWire = kNone;
      x.hop = 0, x.hops = 1;  // BR.patch-io: a stretch kept alone (the wire's others are outside)
      x.drawnTo = kNone;
      keep.edges.push_back(std::move(x));
    }
    keep.x0 = x0 - 8.0f, keep.y0 = y0 - 12.0f, keep.x1 = x1 + 8.0f, keep.y1 = y1 + 8.0f;
    out = std::move(keep);
  }

  // MX.18 (LayoutOptions::root): only the root's module (node 0: Node::rootHost), the sockets and blocks of its circuit
  // area at every depth and the cables among them; one band (the group's track) with nothing of its own. Each cable keeps
  // its stretch (Edge::hop: where its offsets are stored is the same in every model).
  void pruneRoot() {
    ProjectPatch keep;
    keep.scoped = true;
    keep.rooted = true;
    std::vector<uint32_t> map(out.nodes.size(), kNone);
    std::vector<uint32_t> order{rootNode};
    contentsOf(rootNode, order);
    std::sort(order.begin(), order.end());  // model order (the module first: its contents are hit before it)
    const Node& c = out.nodes[rootNode];
    Band band = out.bands[c.band];
    band.source = band.mixer = band.output = band.input = band.tuning = band.audioIn = kNone;
    band.laneX0 = band.laneX1 = band.laneY = band.laneH = band.subH = 0.0f;
    band.devices.clear();
    band.parent = -1;
    band.lastMember = kNone;
    band.depth = 0;
    band.folded = false;
    for (const uint32_t i : order) {
      map[i] = static_cast<uint32_t>(keep.nodes.size());
      keep.nodes.push_back(out.nodes[i]);
      keep.nodes.back().band = 0;
      keep.nodes.back().folded = false;
    }
    for (Node& n : keep.nodes) {
      n.capsule = n.capsule != kNone ? map[n.capsule] : kNone;  // (the root's own: outside, none)
      n.groupIn = n.groupOut = n.strip = kNone;
      n.members.clear();
      if (n.areaIn != kNone) n.areaIn = map[n.areaIn];
      if (n.areaOut != kNone) n.areaOut = map[n.areaOut];
      for (uint32_t& k : n.areaKids) k = map[k];
    }
    band.devices.push_back(0);
    band.x0 = c.areaX, band.x1 = c.areaX + c.areaW, band.y = c.areaY, band.h = c.areaH;
    band.baseX1 = band.x1, band.baseH = band.h;
    keep.bands.push_back(std::move(band));
    for (const Edge& e : out.edges) {
      if (map[e.from] == kNone || map[e.to] == kNone || e.from == rootNode || e.to == rootNode) continue;
      Edge x = e;
      x.from = map[e.from];
      x.to = map[e.to];
      x.graphWire = kNone;
      x.drawnTo = kNone;
      keep.edges.push_back(std::move(x));
    }
    keep.x0 = c.areaX, keep.y0 = c.areaY, keep.x1 = c.areaX + c.areaW, keep.y1 = c.areaY + c.areaH;
    out = std::move(keep);
  }

  // TX.groups (LayoutOptions::scope): only the scope group's capsule, its contents and the wires among them; one band
  // (the group's track) with no source, mixer or strip of its own.
  void prune() {
    uint32_t cap = kNone;
    for (uint32_t i = 0; i < out.nodes.size(); ++i)
      if (out.nodes[i].group && out.nodes[i].groupOpen && out.nodes[i].device == opt.scope) cap = i;
    ProjectPatch keep;
    keep.scoped = true;
    if (cap == kNone) {
      out = std::move(keep);
      return;
    }
    std::vector<uint32_t> map(out.nodes.size(), kNone);
    std::vector<uint32_t> order{cap};
    contentsOf(cap, order);
    std::sort(order.begin(), order.end());  // model order (the capsule first: its contents are hit before it)
    const Node& c = out.nodes[cap];
    Band band = out.bands[c.band];
    band.source = band.mixer = band.output = kNone;
    band.laneX0 = band.laneX1 = band.laneY = band.laneH = band.subH = 0.0f;  // TL.1: no lane in a scoped model
    band.devices.clear();
    band.parent = -1;
    band.lastMember = kNone;
    band.depth = 0;
    for (const uint32_t i : order) {
      map[i] = static_cast<uint32_t>(keep.nodes.size());
      keep.nodes.push_back(out.nodes[i]);
      keep.nodes.back().band = 0;
    }
    for (Node& n : keep.nodes) {
      if (n.capsule != kNone) n.capsule = map[n.capsule];
      if (n.groupIn != kNone) n.groupIn = map[n.groupIn];
      if (n.groupOut != kNone) n.groupOut = map[n.groupOut];
      if (n.strip != kNone) n.strip = map[n.strip];
      for (uint32_t& k : n.members) k = map[k];
      if (n.areaIn != kNone) n.areaIn = map[n.areaIn];  // MX.11
      if (n.areaOut != kNone) n.areaOut = map[n.areaOut];
      for (uint32_t& k : n.areaKids) k = map[k];
    }
    band.devices.push_back(map[cap]);
    band.x0 = c.x, band.x1 = c.x + c.w, band.y = c.y, band.h = c.h;
    keep.bands.push_back(std::move(band));
    for (const Edge& e : out.edges) {
      if (map[e.from] == kNone || map[e.to] == kNone) continue;
      Edge x = e;
      x.from = map[e.from];
      x.to = map[e.to];
      x.graphWire = kNone;
      x.hop = 0, x.hops = 1;  // BR.patch-io: a stretch kept alone (the wire's others are outside)
      x.drawnTo = kNone;
      keep.edges.push_back(std::move(x));
    }
    keep.x0 = c.x, keep.y0 = c.y - 12.0f, keep.x1 = c.x + c.w, keep.y1 = c.y + c.h;
    out = std::move(keep);
  }
};

// The builder of `options.layout` (layouts.cpp).
std::unique_ptr<Builder> makeBuilder(const doc::Project& project, const doc::LoweredProject& lowered, const doc::DeviceLibrary* lib,
                                     const LayoutOptions& options);
// … Islands: nested outlines, from a track's opened groups to the master (arrange_islands.cpp).
std::unique_ptr<Builder> islandsBuilder(const doc::Project& project, const doc::LoweredProject& lowered, const doc::DeviceLibrary* lib,
                                        const LayoutOptions& options);
// … Strips: the bands under each other, each with its lane under its chain (arrange_strips.cpp).
std::unique_ptr<Builder> stripsBuilder(const doc::Project& project, const doc::LoweredProject& lowered, const doc::DeviceLibrary* lib,
                                       const LayoutOptions& options);

}  // namespace pq::views::project_patch
