// The project patch's scene for the circuit canvas (T4.13): model nodes as schematic symbols, model edges as styled
// orthogonal wires, expanded devices opened to their own scenes. See pq/views/project_patch/project_patch_view.h.

#include <algorithm>
#include <cmath>
#include <unordered_map>

#include "internal.h"
#include "pq/views/circuit/cables.h"
#include "pq/views/meta/meta_face.h"
#include "pq/views/project_patch/project_patch_view.h"

namespace pq::views::project_patch {

using circuit::CircuitScene;
using circuit::Glyph;
using circuit::PinSpec;
using circuit::SceneLabel;
using circuit::ScenePin;
using circuit::SceneWire;
using circuit::Symbol;
using circuit::SymbolSpec;
using circuit::WireRate;
using circuit::WireStyle;
using graph::Point2;

namespace {

// TX.resize: sizes in quarter units (a scaled block's size is not a multiple of 4; two sizes never share a tile).
uint64_t bodyKeyOf(const SymbolSpec& s) noexcept {
  return static_cast<uint64_t>(s.symbol) | (static_cast<uint64_t>(s.glyph) << 8) |
         (static_cast<uint64_t>(std::lround(s.w * 4.0f)) << 16) | (static_cast<uint64_t>(std::lround(s.h * 4.0f)) << 36);
}

float pinYOf(const Node& n, size_t i) noexcept { return pinOffset(n, i, true); }  // (an input)

SymbolSpec specOf(const Node& n) {
  if (n.symbol) {  // GU.5b: an atom block is its circuit symbol (pins at the symbol's rows, the symbol's stubs)
    SymbolSpec s = *n.symbol;
    s.w = n.w;
    s.h = n.h;
    s.bodyKey = bodyKeyOf(s);
    return s;
  }
  SymbolSpec s;
  s.w = n.w;
  s.h = n.h;
  s.title = n.title;
  float inStub = 8.0f, outStub = 8.0f;
  switch (n.kind) {
    case NodeKind::Lane: s.symbol = Symbol::Subcircuit; break;  // TL.1: a lane (hidden: the view draws the lane)
    case NodeKind::Track:  // IS.4: drawn as its face, with its sockets on its edge
      s.symbol = Symbol::Subcircuit;
      inStub = outStub = 0.0f;
      break;
    case NodeKind::Sum:
      s.symbol = Symbol::Summer;
      s.glyph = Glyph::Plus;
      outStub = 6.0f;
      if (n.w == n.h) s.glyph = Glyph::None, inStub = outStub = 0.0f;  // IS.4: Islands': a Σ in a ring, its pins on it
      break;
    case NodeKind::Device:
    case NodeKind::Mixer: s.symbol = Symbol::Subcircuit; break;
    case NodeKind::Output:
      s.symbol = Symbol::Output;
      inStub = 4.0f;
      break;
    case NodeKind::Terminal:  // BR.patch-io: an opened group's frame sockets (no body: hidden, its pins drawn as sockets)
      s.symbol = n.inputs.empty() ? Symbol::Input : Symbol::Output;
      inStub = outStub = 0.0f;
      break;
    case NodeKind::Input:    // BR.patch-io: a band's input socket (no body)
    case NodeKind::AudioIn:  // RT.3: an Audio In terminal (its socket; the canvas draws its chip)
      s.symbol = Symbol::Input;
      inStub = outStub = 0.0f;
      break;
    case NodeKind::Tuning:  // BR.tuning-block: drawn as its face (TuningFace), no sockets (BR22.B)
    case NodeKind::Groove:  // GL.2: drawn as its face (GrooveFace), no sockets
    case NodeKind::Strip:   // BR22.B: a group's Mix / OS strip, drawn as its face
      s.symbol = Symbol::Subcircuit;
      inStub = outStub = 0.0f;
      break;
  }
  if (n.face != nullptr) {  // TMM.4: the face draws its jacks (no stubs)
    s.face = n.face;
    inStub = outStub = 0.0f;
  }
  // GU.3: a panel (a closed group's, AP.9 a device type's) draws its sockets on the edges; TX.mixer-look: so does the
  // mixer's face.
  if (n.groupPanel || n.kind == NodeKind::Mixer) inStub = outStub = 0.0f;
  s.inputs.reserve(n.inputs.size());  // SW.P3
  s.outputs.reserve(n.outputs.size());
  for (size_t i = 0; i < n.inputs.size(); ++i) {
    PinSpec p;
    p.y = pinYOf(n, i);
    p.stub = inStub;
    p.label = n.kind == NodeKind::Device || n.kind == NodeKind::Mixer ? n.inputs[i].label : std::string();
    s.inputs.push_back(std::move(p));
  }
  for (size_t i = 0; i < n.outputs.size(); ++i) {
    PinSpec p;
    p.y = pinOffset(n, i, false);
    p.stub = outStub;
    p.label = n.kind == NodeKind::Device || n.kind == NodeKind::Mixer ? n.outputs[i].label : std::string();
    s.outputs.push_back(std::move(p));
  }
  s.bodyKey = bodyKeyOf(s);
  return s;
}

WireStyle styleOf(const Edge& e) {
  WireStyle w;
  w.rate = WireRate::Audio;
  w.error = e.typeError;  // WI.2
  w.lanes = e.lanes;      // FD.2
  w.lanesStereo = e.lanesStereo;  // SL.2
  switch (e.kind) {
    case EdgeKind::Notes:
      w.poly = true;
      w.notes = true;  // TMM.13-fix2 (M10): amber, as the Device view's note cables
      break;
    case EdgeKind::Chain:
    case EdgeKind::Route: break;
    case EdgeKind::Send:
      if (e.silent) w.rate = WireRate::Const;  // lowered, at −∞: drawn dim
      break;
    case EdgeKind::Modulation:
      w.modulation = !e.input;  // TX.groups: into an input it is a signal path (solid)
      if (e.status == doc::WireStatus::Inactive || e.status == doc::WireStatus::Refused) w.rate = WireRate::Const;
      break;
  }
  if (e.frozen) w.rate = WireRate::Const;  // VS.53
  return w;
}

// Orthogonal route from a to b: horizontal first, through the middle.
void zRoute(std::vector<Point2>& pts, Point2 a, Point2 b) {
  pts.push_back(a);
  if (a.y != b.y) {
    const float mx = std::round((a.x + b.x) * 0.5f);
    pts.push_back({mx, a.y});
    pts.push_back({mx, b.y});
  }
  pts.push_back(b);
}

// TX.cables: what a model node is across rebuilds (its kind and its device or track), for a cable's identity.
uint64_t nodeIdentity(const ProjectPatch& pp, uint32_t i) noexcept {
  const Node& n = pp.nodes[i];
  const uint64_t track = n.band < pp.bands.size() ? pp.bands[n.band].track.value : 0;
  switch (n.kind) {
    case NodeKind::Device: return (1ull << 60) | n.device.value;
    case NodeKind::Terminal: return (2ull << 60) | (static_cast<uint64_t>(n.device.value) << 1) | (n.inputs.empty() ? 0u : 1u);
    case NodeKind::Lane: return (3ull << 60) | track;
    case NodeKind::Sum: return (4ull << 60) | track;
    case NodeKind::Mixer: return (5ull << 60) | track;
    case NodeKind::Output: return (6ull << 60) | track;
    case NodeKind::Input: return (7ull << 60) | track;
    case NodeKind::Tuning: return (8ull << 60) | track;
    case NodeKind::AudioIn: return (9ull << 60) | track;  // RT.3
    case NodeKind::Groove: return (10ull << 60) | track;  // GL.2
    case NodeKind::Strip: return (11ull << 60) | n.device.value;  // BR22.B
    case NodeKind::Track: return (12ull << 60) | track;  // IS.4
  }
  return 0;
}

uint64_t mix64(uint64_t h, uint64_t v) noexcept {
  h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
  h ^= h >> 31;
  h *= 0xBF58476D1CE4E5B9ull;
  return h ^ (h >> 29);
}

// A connection's identity: its ends (node and port name) and kind.
uint64_t cableKeyOf(const ProjectPatch& pp, const Edge& e) noexcept {
  const std::hash<std::string> hs;
  uint64_t h = static_cast<uint64_t>(e.kind) + 1;
  h = mix64(h, nodeIdentity(pp, e.from));
  h = mix64(h, e.fromPort < pp.nodes[e.from].outputs.size() ? hs(pp.nodes[e.from].outputs[e.fromPort].name) : e.fromPort);
  h = mix64(h, nodeIdentity(pp, e.to));
  h = mix64(h, e.toPort < pp.nodes[e.to].inputs.size() ? hs(pp.nodes[e.to].inputs[e.toPort].name) : e.toPort);
  return h;
}

}  // namespace

ProjectScene buildProjectScene(const ProjectPatch& pp, std::span<const InnerScene> inner) {
  ProjectScene out;
  out.scene = std::make_shared<CircuitScene>();
  CircuitScene& sc = *out.scene;
  sc.patchName = "project";
  out.sceneNode.assign(pp.nodes.size(), kNone);
  sc.nodes.reserve(pp.nodes.size());  // SW.P3: no regrowth (a re-layout per S-drag step)
  sc.specs.reserve(pp.nodes.size());
  out.modelNode.reserve(pp.nodes.size());
  sc.wires.reserve(pp.edges.size());
  out.modelEdge.reserve(pp.edges.size());
  auto addString = [&](std::string s) {
    sc.strings.push_back(std::move(s));
    return static_cast<uint32_t>(sc.strings.size() - 1);
  };
  auto innerOf = [&](doc::DeviceId d) -> const CircuitScene* {
    for (const InnerScene& s : inner)
      if (s.device == d && s.scene) return s.scene.get();
    return nullptr;
  };

  // Model nodes.
  for (uint32_t i = 0; i < pp.nodes.size(); ++i) {
    const Node& n = pp.nodes[i];
    if (n.kind == NodeKind::Device && n.expanded && innerOf(n.device) != nullptr) continue;
    if (n.group && n.groupOpen) continue;  // TX.groups: an opened group's capsule is its frame (the canvas draws it)
    const uint32_t v = static_cast<uint32_t>(sc.nodes.size());
    out.sceneNode[i] = v;
    out.modelNode.push_back(i);
    sc.specs.push_back(specOf(n));
    const SymbolSpec& spec = sc.specs.back();
    circuit::SceneNode sn;
    sn.x = n.x;
    sn.y = n.y;
    sn.w = n.w;
    sn.h = n.h;
    sn.scale = n.scale;  // TX.resize: its face or panel drawn at it
    sn.minZoom = n.minZoom, sn.boxZoom = n.boxZoom;  // MX.11: inside a circuit area
    sn.sketchZoom = n.sketchZoom;                    // BR.Y: … a sketch while boxed
    sn.level = n.level;                              // CB.2: its cables lie on the area's face, under the area's blocks
    if (n.boxZoom > 0.0f && !n.sketch.empty()) sn.sketch = addString(n.sketch);
    // TL.1: a lane is no block (the view draws it; its cables leave its top edge), a folded band's blocks are hidden.
    // BR.patch-io: frame sockets and a band's input socket are no blocks either: only their pins, drawn as sockets.
    const bool socket = n.kind == NodeKind::Terminal || n.kind == NodeKind::Input || n.kind == NodeKind::AudioIn;  // RT.3
    // MX.18: a rooted model's root module is its area only (ProjectPatch::rooted): not drawn, no face.
    const bool hidden = n.kind == NodeKind::Lane || n.folded || socket || n.rootHost;
    sn.hidden = hidden;
    sc.hiddenNodes += hidden ? 1u : 0u;
    sn.spec = v;
    sn.node = v;
    sn.firstPin = static_cast<uint32_t>(sc.pins.size());
    for (int side = 0; side < 2; ++side) {
      const std::vector<PinSpec>& pins = side == 0 ? spec.inputs : spec.outputs;
      for (size_t k = 0; k < pins.size(); ++k) {
        ScenePin pin;
        pin.input = side == 0;
        pin.x = side == 0 ? n.x : n.x + n.w;
        if (const std::vector<Port>& ports = side == 0 ? n.inputs : n.outputs; k < ports.size()) pin.x += ports[k].x;  // IS.4
        pin.y = n.y + pins[k].y;
        pin.stub = pins[k].stub;
        pin.node = v;
        pin.port = static_cast<uint16_t>(k);
        if (!pins[k].label.empty()) pin.label = addString(pins[k].label);
        if (hidden && !(socket && !n.folded)) pin.visible = false;  // TL.1
        // BR.patch-io: drawn as a module's port — the In side and a band's input as an input (a ring), Out as an output.
        if (socket)
          pin.socket = n.kind == NodeKind::Input || n.kind == NodeKind::AudioIn || !n.outputs.empty() ? circuit::ScenePin::kSocketIn
                                                                                                      : circuit::ScenePin::kSocketOut;
        // TX.mod-all: an anchored param has no pin (its wire ends on the control): an invisible one where the wire
        // meets the block, so the wire's end and the face's "driven" look (FaceJack::name) still find it.
        if (side == 0 && n.inputs[k].anchored) {
          const Point2 at = inputEntry(n, k);
          pin.x = at.x;
          pin.y = at.y;
          pin.stub = 0.0f;
          pin.visible = false;
        }
        // MX.4: a port on its panel's jack: a socket there (drawn and hit by the canvas, not the face's edge jacks).
        if (const std::vector<Port>& ports = side == 0 ? n.inputs : n.outputs; k < ports.size() && ports[k].jack && !hidden) {
          const Point2 at = side == 0 ? inputEntry(n, k) : outPortPoint(n, k);
          pin.x = at.x;
          pin.y = at.y;
          pin.stub = 0.0f;
          pin.visible = true;
          pin.socket = side == 0 ? circuit::ScenePin::kSocketIn : circuit::ScenePin::kSocketOut;
        }
        // TX.orbit-ports: a main port on the block's outline, where the layout settled it (the canvas moves it live).
        if (portOrbits(n, k, side == 0)) {
          const Node::Orbit& o = side == 0 ? n.orbitIn : n.orbitOut;
          pin.x = o.at.x;
          pin.y = o.at.y;
          pin.stub = 0.0f;
          pin.orbit = true;
          pin.pinned = o.pinned;
          pin.angle = o.angle;
          pin.orbitKey = mix64(nodeIdentity(pp, i), side == 0 ? 0x1Bu : 0x2Bu);
        }
        sc.pins.push_back(pin);
      }
    }
    sn.pinCount = static_cast<uint32_t>(sc.pins.size()) - sn.firstPin;
    if (n.orbitIn.on || n.orbitOut.on || (n.outline.round && n.outline.valid())) sn.outline = n.outline;  // TX.orbit-ports; SM.9: a round body's hit
    sc.nodes.push_back(sn);
    // MX.11: a circuit area's In sockets are named (the member each brings in: a letter), right of the socket.
    if (!n.folded && n.kind == NodeKind::Terminal && n.capsule < pp.nodes.size() && pp.nodes[n.capsule].circuit && !n.outputs.empty())
      for (uint32_t k = 0; k < sn.pinCount; ++k) {
        const ScenePin& pin = sc.pins[sn.firstPin + k];
        if (pin.input || pin.port >= n.outputs.size() || n.outputs[pin.port].label.empty()) continue;
        SceneLabel lb;
        lb.x0 = pin.x + 5.0f * n.scale;
        lb.x1 = pin.x + 40.0f * n.scale;
        lb.y = pin.y - 9.0f * n.scale;
        lb.text = addString(n.outputs[pin.port].label);
        lb.align = SceneLabel::Align::Left;
        lb.role = SceneLabel::Role::Pin;
        lb.node = v;
        sc.labels.push_back(lb);
      }
    if (hidden) continue;  // TL.1: no face, no labels
    if (n.face != nullptr) sc.faces.push_back({v, n.face, std::string(), n.device.value});  // TMM.4: the device itself
    // GU.3: a closed group with a panel is drawn as it (GroupPanelFace: the view's panelMaker makes it; a new size is a
    // new face, a new panel of the same size is the same face, which follows the document). AP.9: so is a device whose
    // type supplies its panel (a fold opened or closed: a new size, a new face).
    if (n.groupPanel) {
      circuit::SceneFace f;
      f.node = v;
      f.owner = n.device.value;
      const std::string_view prefix = n.kind == NodeKind::Strip ? kStripFacePrefix : n.valueKnob ? kValueKnobFacePrefix : n.typePanel ? kTypePanelFacePrefix : kGroupPanelFacePrefix;
      // SW.P3: its own size (unscaled): an S-drag step keeps the face (the canvas redraws it at the new scale) where a
      // scaled size made a new face, its elements built again, every step.
      const float k = n.scale > 0.0f ? n.scale : 1.0f;
      f.path.reserve(prefix.size() + 16);  // (one allocation)
      f.path.append(prefix).append(std::to_string(std::lround(n.w / k))).append("x").append(std::to_string(std::lround(n.h / k)));
      if (n.kind == NodeKind::Strip && !pp.nudged && n.capsule < pp.nodes.size() && pp.nodes[n.capsule].groupOpen) f.path.push_back(kStripWithPreset);  // IS.8
      f.panel = true;
      sc.faces.push_back(std::move(f));
    }
    // VP.6: a node editor is drawn as its editor face (EditorFace: the view's panelMaker makes it). Its title is the
    // face's own strip. BR.S (audit finding 2): ONE face per device whatever its sizes — the face reads them from the
    // node whenever a scene is set (a size in the path made a new face of every size change: one in the middle of a
    // press, as Configure adding a strip row for the knob being turned, lost the press).
    if (n.editor) {
      circuit::SceneFace f;
      f.node = v;
      f.owner = n.device.value;
      f.path = std::string(kEditorFacePrefix);
      f.panel = true;
      sc.faces.push_back(std::move(f));
    }
    // PB.4: a plugin block not showing its editor is its plugin face (PluginFace: the view's panelMaker makes it; the
    // block's unscaled size: a new size is a new face).
    if (n.pluginFace) {
      circuit::SceneFace f;
      f.node = v;
      f.owner = n.device.value;
      f.path = std::string(kPluginFacePrefix) + std::to_string(std::lround(n.w / n.scale)) + "x" + std::to_string(std::lround(n.h / n.scale));
      f.panel = true;
      sc.faces.push_back(std::move(f));
    }
    // TX.mixer-look: a track's mixer is drawn as its face (MixerFace: the view's panelMaker makes it); a new size (sends,
    // expanded) is a new face.
    if (n.kind == NodeKind::Mixer && n.band < pp.bands.size()) {
      circuit::SceneFace f;
      f.node = v;
      f.owner = pp.bands[n.band].track.value;
      f.path = mixerFacePath(n);
      f.panel = true;
      sc.faces.push_back(std::move(f));
    }
    if (n.kind == NodeKind::Track && n.band < pp.bands.size()) {  // IS.4
      circuit::SceneFace f;
      f.node = v;
      f.owner = pp.bands[n.band].track.value;
      f.path = std::string(kTrackFacePrefix);
      f.panel = true;
      sc.faces.push_back(std::move(f));
    }
    // BR.tuning-block: a MIDI band's tuning block is drawn as its face (TuningFace: the view's panelMaker makes it; closed
    // and opened are two faces, the open one hosting the wheel). Its title is the face's own.
    if (n.kind == NodeKind::Tuning && n.band < pp.bands.size()) {
      circuit::SceneFace f;
      f.node = v;
      f.owner = pp.bands[n.band].track.value;
      f.path = tuningFacePath(n);
      f.panel = true;
      sc.faces.push_back(std::move(f));
    }
    // GL.2: a band's groove block is drawn as its face (GrooveFace; closed and opened are two faces).
    if (n.kind == NodeKind::Groove && n.band < pp.bands.size()) {
      circuit::SceneFace f;
      f.node = v;
      f.owner = pp.bands[n.band].track.value;
      f.path = grooveFacePath(n);
      f.panel = true;
      sc.faces.push_back(std::move(f));
    }
    // Labels: titles as buildScene places them; pin labels inside blocks.
    SceneLabel title;
    title.node = v;
    title.text = addString(n.title);
    title.role = SceneLabel::Role::Title;
    title.x0 = n.x + 8.0f;
    title.x1 = n.x + n.w - 8.0f;
    switch (n.kind) {
      case NodeKind::Lane:
      case NodeKind::Track: title.node = UINT32_MAX; break;  // (hidden; its face says it)
      case NodeKind::Device:
        title.y = n.y + 8.0f;
        if (n.editor || n.pluginFace) title.node = UINT32_MAX;  // VP.6 / PB.4: the face's strip says it
        // GU.5b: an atom block's symbol carries a name only in a box (frac, cents_to_hz …), centred; the rest say it.
        if (n.symbol) {
          sc.strings[title.text] = n.symbol->title;
          title.y = n.y + n.h * 0.5f;
          if (n.symbol->title.empty() || (n.symbol->symbol != Symbol::Box && n.symbol->symbol != Symbol::Unknown)) title.node = UINT32_MAX;
        }
        break;
      case NodeKind::Mixer: title.y = n.y + 8.0f; break;
      case NodeKind::Output:
        title.x0 = n.x + 7.0f;
        title.x1 = n.x + n.w - 6.0f;
        title.y = n.y + n.h * 0.5f;
        break;
      case NodeKind::Terminal:  // TMM.13-fix2 (MM review M9): under the terminal's symbol, not clipped by its outline
        title.x0 = n.x - 4.0f;
        title.x1 = n.x + n.w + 4.0f;
        title.y = n.y + n.h + 3.0f;
        break;
      case NodeKind::Sum:
      case NodeKind::Input:
      case NodeKind::AudioIn:  // RT.3: the canvas draws its chip
      case NodeKind::Tuning:
      case NodeKind::Strip:
      case NodeKind::Groove: title.node = UINT32_MAX; break;  // the symbol says it (an input socket: hidden; a tuning / groove block: its face)
    }
    if (title.node != UINT32_MAX) sc.labels.push_back(title);
    // TMM.13-fix2 (MM review "UI and aesthetic" 8): in a scoped canvas (the free-device rack, a group's panel) a face has
    // no chain around it to say what it is: its device's name rides on it, as a binding name does in a circuit.
    if (pp.scoped && !pp.rooted && n.kind == NodeKind::Device && n.face != nullptr && !n.title.empty()) {
      SceneLabel cap;
      cap.node = v;
      cap.text = addString(n.title.starts_with("meta:") ? std::string(n.face->name) : n.title);  // not the patch id
      cap.role = SceneLabel::Role::Caption;
      const ui::Vec2 at = faceCaptionAt(*n.face);
      cap.x0 = n.x + at.x * n.scale;
      cap.x1 = n.x + n.w;
      cap.y = n.y + at.y * n.scale;
      cap.align = SceneLabel::Align::Left;
      sc.labels.push_back(cap);
    }
    for (uint32_t k = 0; k < sn.pinCount; ++k) {
      const ScenePin& pin = sc.pins[sn.firstPin + k];
      if (pin.label == UINT32_MAX || !pin.visible) continue;
      SceneLabel lb;
      const float half = (n.w - 16.0f) * 0.5f;
      lb.x0 = pin.input ? n.x + 11.0f : n.x + n.w - 8.0f - half;
      lb.x1 = pin.input ? n.x + 8.0f + half : n.x + n.w - 11.0f;
      lb.y = pin.y;
      lb.text = pin.label;
      lb.align = pin.input ? SceneLabel::Align::Left : SceneLabel::Align::Right;
      lb.role = SceneLabel::Role::Pin;
      lb.node = v;
      sc.labels.push_back(lb);
    }
  }

  // Model edges.
  std::unordered_map<uint32_t, uint32_t> nets;  // model net → scene net
  auto netOf = [&](uint32_t modelNet) { return nets.try_emplace(modelNet, static_cast<uint32_t>(nets.size())).first->second; };  // (SW.P3: no node for a known net)
  auto addWire = [&](const std::vector<Point2>& pts, WireStyle style, uint32_t net, uint32_t modelEdge) {
    SceneWire sw;
    sw.firstPoint = static_cast<uint32_t>(sc.points.size());
    sw.pointCount = static_cast<uint32_t>(pts.size());
    sw.style = style;
    sw.net = net;
    sw.wire = static_cast<graph::WireIndex>(sc.wires.size());
    sw.hidden = pts.empty();  // T4.15: a hidden wire of an opened device (no points, no segments)
    sw.x0 = sw.x1 = pts.empty() ? 0.0f : pts[0].x;
    sw.y0 = sw.y1 = pts.empty() ? 0.0f : pts[0].y;
    for (const Point2& q : pts) {
      sw.x0 = std::min(sw.x0, q.x), sw.x1 = std::max(sw.x1, q.x);
      sw.y0 = std::min(sw.y0, q.y), sw.y1 = std::max(sw.y1, q.y);
    }
    const auto w = static_cast<uint32_t>(sc.wires.size());
    for (uint32_t i = 0; i + 1 < pts.size(); ++i) sc.segments.push_back({w, sw.firstPoint + i});
    sc.points.insert(sc.points.end(), pts.begin(), pts.end());
    sc.wires.push_back(sw);
    out.modelEdge.push_back(modelEdge);
  };
  std::vector<Point2> cablePts;
  for (uint32_t k = 0; k < pp.edges.size(); ++k) {
    const Edge& e = pp.edges[k];
    if (e.points.size() < 2) continue;
    WireStyle style = styleOf(e);
    // TMM.13-fix2 (M10): a note output's wire (Hz, gate, velocity into a param or an input) is a note wire.
    if (e.kind == EdgeKind::Modulation && playsTrack(pp.nodes[e.from].kind)) style.notes = true;
    const bool cable = e.cable;
    if (cable && e.ortho) {  // CB.1: an orthogonal cable: its two ends (routeOrthoWires below gives it its path)
      cablePts.assign({e.points.front(), e.points.back()});
      addWire(cablePts, style, netOf(e.net), k);
    } else if (cable) {  // TX.cables: its rest shape between its two ends (the canvas animates it from there)
      const Point2 a = e.points.front(), b = e.points.back();
      // CB.3: one that would hang across its source block goes round it (the canvas's rest shape too).
      circuit::CableBox around;
      if (const uint32_t v = out.sceneNode[e.from]; v != kNone && e.from != e.to) {
        const circuit::SceneNode& sn = sc.nodes[v];
        around = {sn.x, sn.y, sn.x + sn.w, sn.y + sn.h};
      }
      const bool routed = circuit::cableGoesAround(a, b, around);
      const uint32_t n = routed ? circuit::kCableMaxPoints : circuit::cablePointCount(std::hypot(b.x - a.x, b.y - a.y));
      cablePts.resize(n);
      // BR.F: a block's output into its own input: a deep U under the block (its ports turned down: model orbit()).
      if (e.from == e.to) circuit::cableRestSolved(a, b, n, cablePts.data(), circuit::kLoopCableSlack);
      else if (routed) circuit::cableRestAround(a, b, around, n, cablePts.data());
      else circuit::cableRest(a, b, n, cablePts.data());
      addWire(cablePts, style, netOf(e.net), k);
    } else {
      addWire(e.points, style, netOf(e.net), k);
    }
    SceneWire& sw = sc.wires.back();
    sw.cable = cable;
    sw.curve = e.curve;  // IS.4
    sw.dashed = e.curve && e.kind == EdgeKind::Send;
    sw.quiet = !pp.islands.empty() && style.modulation && pp.nodes[e.from].band != pp.nodes[e.to].band;  // IS.5
    if (cable) sw.cableKey = cableKeyOf(pp, e);
    if (cable && e.ortho) sw.ortho = true, sw.dirA = e.dirA, sw.dirB = e.dirB, sw.route = e.route;  // CB.1
    if (cable && !e.ortho && e.from == e.to) sw.cableSlack = circuit::kLoopCableSlack;
    const uint32_t a = out.sceneNode[e.from], b = out.sceneNode[e.to];
    sw.fromPin = a != kNone ? sc.nodes[a].firstPin + static_cast<uint32_t>(pp.nodes[e.from].inputs.size()) + e.fromPort : 0;
    sw.toPin = b != kNone ? sc.nodes[b].firstPin + e.toPort : 0;
    // TX.drag-grow: the chain into / out of an opened capsule ends on its frame's edge (no pin): it moves with the
    // terminal at that edge (a drag that moves or grows the capsule moves its end). BR.patch-io: and plugs into that
    // terminal's socket of the same port (the capsule's port k is its terminal's port k).
    if (a == kNone && pp.nodes[e.from].group && pp.nodes[e.from].groupOpen && pp.nodes[e.from].groupOut != kNone) {
      const uint32_t t = out.sceneNode[pp.nodes[e.from].groupOut];
      sw.fromNode = t;
      if (t != kNone && e.fromPort < sc.nodes[t].pinCount) sw.fromPin = sc.nodes[t].firstPin + e.fromPort;  // (its inputs)
    }
    if (b == kNone && pp.nodes[e.to].group && pp.nodes[e.to].groupOpen && pp.nodes[e.to].groupIn != kNone) {
      const uint32_t t = out.sceneNode[pp.nodes[e.to].groupIn];
      sw.toNode = t;
      if (t != kNone && e.toPort < sc.nodes[t].pinCount) sw.toPin = sc.nodes[t].firstPin + e.toPort;  // (its outputs)
    }
    // BR.patch-io: a bus drawn to its band's input socket ends there.
    if (e.drawnTo != kNone && e.drawnTo < pp.nodes.size() && out.sceneNode[e.drawnTo] != kNone) {
      const uint32_t t = out.sceneNode[e.drawnTo];
      sw.toNode = t;
      sw.toPin = sc.nodes[t].firstPin;
    }
    // TX.mod-all: it goes on over the face to the control of its param (CircuitCanvas draws that part).
    if (b != kNone && !pp.nodes[e.to].folded && e.toPort < pp.nodes[e.to].inputs.size() && pp.nodes[e.to].inputs[e.toPort].anchored) {
      const Port& q = pp.nodes[e.to].inputs[e.toPort];
      sw.control = addString(q.anchorKey.empty() ? q.name : q.anchorKey);
    }
  }
  // Pins are connected where an edge ends.
  for (const Edge& e : pp.edges) {
    const uint32_t a = out.sceneNode[e.from], b = out.sceneNode[e.to];
    if (a != kNone) sc.pins[sc.nodes[a].firstPin + pp.nodes[e.from].inputs.size() + e.fromPort].connected = true;
    if (b != kNone) sc.pins[sc.nodes[b].firstPin + e.toPort].connected = true;
  }

  // Expanded devices: the device patch's scene inside the block's frame, its terminals joined to the frame's pins.
  for (uint32_t i = 0; i < pp.nodes.size(); ++i) {
    const Node& n = pp.nodes[i];
    if (out.sceneNode[i] != kNone || n.kind != NodeKind::Device) continue;
    const CircuitScene* in = innerOf(n.device);
    if (in == nullptr) continue;
    const float ox = n.x + metrics::kExpandedPad - in->x0, oy = n.y + 16.0f + metrics::kExpandedPad - in->y0;
    const auto nodeBase = static_cast<uint32_t>(sc.nodes.size()), pinBase = static_cast<uint32_t>(sc.pins.size());
    const auto specBase = static_cast<uint32_t>(sc.specs.size()), stringBase = static_cast<uint32_t>(sc.strings.size());
    sc.specs.insert(sc.specs.end(), in->specs.begin(), in->specs.end());
    sc.strings.insert(sc.strings.end(), in->strings.begin(), in->strings.end());
    for (const circuit::SceneNode& s : in->nodes) {
      circuit::SceneNode d = s;
      d.x += ox;
      d.y += oy;
      d.spec += specBase;
      d.firstPin += pinBase;
      d.node = static_cast<graph::NodeIndex>(nodeBase + s.node);
      sc.nodes.push_back(d);
      out.modelNode.push_back(i);
    }
    for (const ScenePin& s : in->pins) {
      ScenePin d = s;
      d.x += ox;
      d.y += oy;
      d.node = static_cast<graph::NodeIndex>(nodeBase + s.node);
      if (d.label != UINT32_MAX) d.label += stringBase;
      sc.pins.push_back(d);
    }
    for (const circuit::SceneFace& f : in->faces)  // TMM.4: meta calls inside the opened device: its state
      sc.faces.push_back({nodeBase + f.node, f.type, f.path, n.device.value});
    for (const SceneLabel& s : in->labels) {
      SceneLabel d = s;
      d.x0 += ox;
      d.x1 += ox;
      d.y += oy;
      d.text += stringBase;
      if (d.node != UINT32_MAX) d.node += nodeBase;
      sc.labels.push_back(d);
    }
    const uint32_t netBase = static_cast<uint32_t>(nets.size()) + 1;
    uint32_t maxNet = 0;
    std::vector<Point2> pts;
    for (const SceneWire& s : in->wires) {
      pts.assign(in->points.begin() + s.firstPoint, in->points.begin() + s.firstPoint + s.pointCount);
      for (Point2& q : pts) q = {q.x + ox, q.y + oy};
      if (s.hidden) pts.clear();
      addWire(pts, s.style, netBase + s.net, kNone);
      sc.wires.back().fromPin = s.fromPin + pinBase;
      sc.wires.back().toPin = s.toPin + pinBase;
      sc.wires.back().inactive = s.inactive;
      maxNet = std::max(maxNet, s.net);
    }
    for (uint32_t q = 0; q <= maxNet; ++q) netOf((1u << 31) | (netBase + q));  // keep later nets unique
    // TMM.12: its oversample regions' washes (an `oversample(hq)` region while hq > 1).
    for (const circuit::SceneRegion& r : in->regions) {
      circuit::SceneRegion d = r;
      d.x0 += ox, d.x1 += ox, d.y0 += oy, d.y1 += oy;
      d.text += stringBase;
      d.firstRect = static_cast<uint32_t>(sc.regionRects.size());
      for (uint32_t k = r.firstRect; k < r.firstRect + r.rectCount; ++k) {
        circuit::SceneRect q = in->regionRects[k];
        q.x0 += ox, q.x1 += ox, q.y0 += oy, q.y1 += oy;
        sc.regionRects.push_back(q);
      }
      sc.regions.push_back(d);
    }
    // Connectors: frame pin → the terminal of that name (inputs: `in`, params; outputs: `out`, exports).
    // Searched from the end: a patch declares each name once; a rack's circuit (T5.x-circuit-chain) appends its own
    // terminals after its devices' scenes, whose `in` / `out` must not be taken for the rack's.
    auto terminal = [&](std::string_view name, bool input) -> uint32_t {
      for (uint32_t v = static_cast<uint32_t>(in->nodes.size()); v-- > 0;) {
        const SymbolSpec& s = in->specs[in->nodes[v].spec];
        const bool isIn = s.symbol == Symbol::Input || s.symbol == Symbol::Param;
        const bool isOut = s.symbol == Symbol::Output || s.symbol == Symbol::Export;
        if (s.title == name && (input ? isIn : isOut)) return in->nodes[v].hidden ? kNone : nodeBase + v;
      }
      return kNone;
    };
    WireStyle conn;
    conn.rate = WireRate::Audio;
    for (size_t k = 0; k < n.inputs.size(); ++k) {
      const uint32_t t = terminal(n.inputs[k].name, true);
      if (t == kNone) continue;
      const circuit::SceneNode& tn = sc.nodes[t];
      pts.clear();
      zRoute(pts, {n.x, n.y + pinYOf(n, k)}, {tn.x, tn.y + tn.h * 0.5f});
      WireStyle s = conn;
      if (sc.specs[tn.spec].symbol == Symbol::Param) s.rate = WireRate::Param;
      addWire(pts, s, netOf((1u << 31) | (0x40000000u + nodeBase + static_cast<uint32_t>(k))), kNone);
    }
    for (size_t k = 0; k < n.outputs.size(); ++k) {
      const uint32_t t = terminal(n.outputs[k].name, false);
      if (t == kNone) continue;
      const circuit::SceneNode& tn = sc.nodes[t];
      pts.clear();
      zRoute(pts, {tn.x + tn.w, tn.y + tn.h * 0.5f}, {n.x + n.w, n.y + pinOffset(n, k, false)});
      addWire(pts, conn, netOf((1u << 31) | (0x50000000u + nodeBase + static_cast<uint32_t>(k))), kNone);
    }
  }

  const float include[4] = {pp.x0, pp.y0, pp.x1, pp.y1};
  circuit::routeOrthoWires(sc);  // CB.1: the signal cables' orthogonal paths (bundled), before the grid
  circuit::indexScene(sc, pp.bands.empty() ? nullptr : include);
  return out;
}

}  // namespace pq::views::project_patch
