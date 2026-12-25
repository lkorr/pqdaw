// The project patch view's canvas (T4.13): the bands and group containers under the circuit, the clip strips, mixer
// strips, badges and readouts over it, and the edit gestures. See pq/views/project_patch/project_patch_view.h.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#include "../common/drag.h"
#include "../common/paint.h"
#include "../common/selected_track.h"
#include "pq/document/audio_in.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/modules.h"
#include "pq/document/lanes.h"
#include "pq/document/plugin_devices.h"
#include "pq/ui/theme.h"
#include "internal.h"
#include "pq/ui/lines.h"
#include "pq/ui/face_painter.h"
#include "pq/views/browser/preset_menu.h"
#include "pq/views/browser/sample_picker.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/circuit/cables.h"
#include "pq/views/circuit/probes.h"
#include "pq/views/devices/analysis.h"
#include "pq/views/mixer/mixer.h"
#include "pq/views/meta/face_targets.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/panel/panel_window.h"
#include "pq/views/project_patch/project_patch_view.h"

namespace pq::views::project_patch {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

namespace {

// TMM.10-fix2: a MIDI track's note source (TL.1: its lane), whose outputs start wires.
bool isNoteSource(const ProjectPatch& pp, const Node& n) noexcept {
  return n.kind == NodeKind::Lane && n.band < pp.bands.size() && pp.bands[n.band].kind == doc::TrackKind::Midi;
}
// TX.all-free: a band's source (TL.1: its lane, or a Σ): its output 0 is the track's own signal (its notes, its clips,
// its sum), a wire's kMainPort source.
bool isTrackSource(const Node& n) noexcept { return n.kind == NodeKind::Lane || n.kind == NodeKind::Sum; }
// TL.1: a node the canvas draws and hits (a lane is no block; a folded band's blocks are hidden).
bool shownNode(const Node& n) noexcept { return n.kind != NodeKind::Lane && !n.folded && !n.rootHost; }  // (MX.18: a rooted model's root module)
// Whether a press on output pin `pin` starts a wire: a device's (TX.patching: any output, its main one too), a mixer's
// (route, sends), a track's source (TX.all-free: its own signal; a MIDI track's note outputs).
bool wireSource(const ProjectPatch& pp, const Node& n) noexcept {
  (void)pp;
  return n.kind == NodeKind::Device || n.kind == NodeKind::Mixer || isTrackSource(n) ||
         (n.kind == NodeKind::Terminal && !n.outputs.empty());  // TX.groups: a group's In terminal
}
// TX.groups: a node a wire may end on (a device, or a group's Out terminal; TX.all-free: a track's mixer).
bool wireEnd(const Node& n) noexcept {
  return n.kind == NodeKind::Device || n.kind == NodeKind::Mixer || (n.kind == NodeKind::Terminal && !n.inputs.empty());
}

// GU.2: whether model node `n` sits inside the opened capsule `cap` at any depth.
static bool insideNode(const ProjectPatch& pp, uint32_t n, uint32_t cap) noexcept {
  if (cap == kNone) return false;
  uint32_t guard = 0;
  for (uint32_t c = n < pp.nodes.size() ? pp.nodes[n].capsule : kNone; c != kNone && c < pp.nodes.size() && guard < 32;
       c = pp.nodes[c].capsule, ++guard)
    if (c == cap) return true;
  return false;
}

// RT.3: the start of a cable drawn from output pin `from` onto an Audio In (a block's output, a group member's through
// its "<port>@<id>", a track's source, a mixer's out); nullopt: a pin no Audio In cable starts at (a send pin).
static std::optional<doc::Wire> audioInStart(const ProjectPatch& pp, const ProjectCanvas::PinHit& from) {
  if (!from.valid() || from.input || from.node >= pp.nodes.size()) return std::nullopt;
  const Node& a = pp.nodes[from.node];
  if (from.port >= a.outputs.size() || a.band >= pp.bands.size()) return std::nullopt;
  doc::Wire w;
  const std::string& port = a.outputs[from.port].name;
  if (a.kind == NodeKind::Mixer) {
    if (port != "out") return std::nullopt;
    w.mixerOut = pp.bands[a.band].track;
  } else if (a.kind == NodeKind::Lane || a.kind == NodeKind::Sum) {
    w.noteSource = pp.bands[a.band].track;
    if (from.port != 0) w.port = port;
  } else if (a.kind == NodeKind::Device || a.kind == NodeKind::Terminal) {
    w.from = a.device;
    w.port = port;
    if (const size_t at = w.port.rfind('@'); at != std::string::npos && a.group) {
      w.from = doc::DeviceId{static_cast<uint32_t>(std::stoul(w.port.substr(at + 1)))};
      w.port.resize(at);
    }
  } else {
    return std::nullopt;
  }
  return w;
}

// TX.patching: the port of node `n`'s input pin `i` a wire dropped on it targets, or null. TX.all-free: an instrument's
// `notes` and a rack's own input are their main inputs (kMainPort: the main path's notes / audio).
const Port* wireTarget(const Node& n, uint32_t i) noexcept {
  if (!wireEnd(n) || i >= n.inputs.size()) return nullptr;
  return &n.inputs[i];
}

// BR21.D: a warning's reason as tooltip lines of at most ~60 characters (broken at spaces; UTF-8 kept whole).
std::string wrapTip(std::string_view text) {
  constexpr size_t kLine = 60;
  std::string out;
  size_t col = 0;
  for (size_t b = 0; b < text.size();) {
    size_t e = text.find(' ', b);
    if (e == std::string_view::npos) e = text.size();
    const std::string_view word = text.substr(b, e - b);
    if (col > 0 && col + 1 + word.size() > kLine) {
      out += '\n';
      col = 0;
    } else if (col > 0) {
      out += ' ';
      ++col;
    }
    out += word;
    col += word.size();
    b = e + 1;
  }
  return out;
}

}  // namespace

ProjectCanvas::ProjectCanvas(ProjectPatchView& view) : CircuitCanvas("patch-canvas"), view_(view) {
  setPinStubsNearOnly(true);  // M4 review L13: the overview reads as blocks and wires
  setTerminalPillMinZoom(kFarZoom);  // T5.x-circuit-chain: opened devices' terminals named from Mid up
  // TMM.4: faces edit their instance in the document: a chain meta device's own params (path ""), or a meta call's
  // inside an opened device (its name path); one undo step per drag.
  faceBinder = [this](const circuit::SceneFace& f) {
    FaceBinding b;
    if (f.type == nullptr || f.owner == 0) return b;
    b.target = std::make_unique<DocTarget>(view_.context(), doc::DeviceId{f.owner}, f.path, *f.type);
    if (view_.faceVoices) b.voices = view_.faceVoices(doc::DeviceId{f.owner}, f.path);
    // TX.spectrum: a chain Spectrum device's face reads the device's analysis tap.
    if (f.path.empty()) b.analysis = [ctx = &view_.context(), id = f.owner] { return ctx->analysisFeed(doc::DeviceId{id}); };
    return b;
  };
  // The blocks drawn as panels (closed groups, AP.9 type panels, value knobs, mixers, tuning blocks): the view's.
  panelMaker = [this](const circuit::SceneFace& f) { return view_.makePanel(f); };
  onFacesMade = [this] { view_.refreshAutomation(); };  // TL.6: the new faces' automated controls
  onFacesDropped = [this] {
    if (devices::AnalysisHub* hub = view_.context().analysisHub()) (void)hub->trim();
  };
  onHoverChanged = [this](const circuit::CanvasHit& hit) {
    uint32_t edge = kNone;
    const ProjectScene& ps = view_.scene();
    if (hit.kind == circuit::CanvasHit::Kind::Wire && hit.index < ps.modelEdge.size()) edge = ps.modelEdge[hit.index];
    view_.updateReadout(edge);
  };
}

Rect ProjectCanvas::deviceRect(float x, float y, float w, float h) const {
  const Vec2 a = toDevice({x, y}), b = toDevice({x + w, y + h});
  return {a.x, a.y, b.x, b.y};
}

ProjectCanvas::PinHit ProjectCanvas::pinAt(Vec2 d) const {
  const ProjectPatch& pp = view_.patch();
  graph::Point2 w = toWorld(d);
  const float wx = w.x;
  const bool onColumn = columnBandAt(d) != kNone;  // CI.2: the column covers the blocks under it
  const float s = deviceScale();
  const float reach = 8.0f * (tree() ? tree()->scale() : 1.0f) / std::max(s, 1e-6f);
  PinHit best;
  float bestD = reach;
  const float floorReach = 2.0f * (tree() ? tree()->scale() : 1.0f) / std::max(s, 1e-6f);
  // BR.patch-io: an opened group's frame socket is two pins at one point — the capsule's (outside) and its terminal's
  // (inside). While a cable is drawn out of an output the input there is meant (a drop into the group's input, onto its
  // Out); else the output (a press draws from the group's In, from its output). Only the main sockets' terminal pins are
  // pressed: a crossing socket is the capsule's port (a drop onto the param inside, a press on an output draws from the
  // block inside).
  const bool wantInput = from_.valid() && !from_.input;
  for (uint32_t i = 0; i < pp.nodes.size(); ++i) {
    const Node& n = pp.nodes[i];
    if (!shownNode(n)) continue;  // TL.1
    if (n.kind == NodeKind::Input) {
      // BR22.B: a track's input jack is its lane's signal (its notes, its clips): a press there draws a cable of it, however
      // many it has. A summing band's is drawn only (what reaches it is the Σ's).
      const uint32_t src = n.band < pp.bands.size() ? pp.bands[n.band].source : kNone;
      if (src == kNone || pp.nodes[src].kind != NodeKind::Lane || pp.nodes[src].outputs.empty() || wantInput || onColumn) continue;
      const float dd = std::max(std::fabs(w.x - n.x), std::fabs(w.y - n.y));
      if (dd <= bestD) bestD = dd, best = {src, 0, false};
      continue;
    }
    if (onColumn && !columnNode(i)) continue;
    w.x = columnNode(i) ? wx - columnDx_ : wx;
    if (view().zoom < n.minZoom) continue;  // MX.11: in a circuit area too small to edit (the press is its face's)
    // TX.orbit-ports: an orbiting port sits outside the block (a port's width at its scale).
    const float out = n.orbitIn.on || n.orbitOut.on ? 2.0f * (circuit::kOrbitPortR + circuit::kOrbitGap) * n.scale : 0.0f;
    if (w.x < n.x - reach - out || w.x > n.x + n.w + reach + out) continue;
    // TX.ports-always: a symbol's leads may sit above or below its body (an atom with many inputs, noise_step's ten):
    // the rows its pins take, so every drawn lead is pressable.
    float y0 = n.y, y1 = n.y + n.h;
    if (n.symbol)
      for (const std::vector<circuit::PinSpec>* pins : {&n.symbol->inputs, &n.symbol->outputs})
        for (const circuit::PinSpec& q : *pins) y0 = std::min(y0, n.y + q.y), y1 = std::max(y1, n.y + q.y);
    if (w.y < y0 - reach - out || w.y > y1 + reach + out) continue;
    // TX.block-drag: a small block's pins reach a part of its size (its middle stays its body: it can be grabbed).
    const float nodeReach = n.kind == NodeKind::Device ? std::min(reach, std::max(floorReach, kSmallPinReach * std::min(n.w, n.h))) : reach;
    // BR.ui (user: "need to be able to drag cables from mixer output"): a face draws its ports as sockets jackInset() in
    // from its edge (Face::paintJacks: a mixer's out 5 units in, ×2 at its default scale): such a port is pressed where it
    // is drawn as well as on the edge its lead starts from (zoomed in, the socket is far outside the edge's reach).
    const Face* face = nullptr;
    if (const ProjectScene& ps = view_.scene(); i < ps.sceneNode.size() && ps.sceneNode[i] != kNone) face = hostedFace(ps.sceneNode[i]);
    const float inset = face != nullptr ? face->jackInset() * n.scale : 0.0f;
    for (int side = 0; side < 2; ++side) {
      const auto& ports = side == 0 ? n.inputs : n.outputs;
      const float px = side == 0 ? n.x : n.x + n.w;
      const float sx = side == 0 ? px + inset : px - inset;  // the drawn socket's x (= px without a face)
      for (size_t k = 0; k < ports.size(); ++k) {
        if (side == 0 && ports[k].anchored) continue;  // TX.mod-all: no pin (its wire ends on the face's control)
        // BR.patch-io (above); MX.11: a circuit area's sockets are each a member's port (pressed, dropped on)
        if (n.kind == NodeKind::Terminal && k > 0 && !(n.capsule < pp.nodes.size() && pp.nodes[n.capsule].circuit)) continue;
        if (ports[k].jack) {  // MX.4: a panel's jack — on its socket (a port's size, at least a few px)
          const graph::Point2 at = side == 0 ? inPortPoint(n, k) : outPortPoint(n, k);
          const float dd = std::max(std::fabs(w.x - at.x), std::fabs(w.y - at.y));
          const float us = tree() ? tree()->scale() : 1.0f;
          const float jackReach = std::max(circuit::kOrbitPortR * n.scale + 1.0f / std::max(s, 1e-6f), 6.0f * us / std::max(s, 1e-6f));
          if (dd <= jackReach && dd <= bestD) {
            bestD = dd;
            best = {i, static_cast<uint32_t>(k), side == 0};
          }
          continue;
        }
        const float dy = std::fabs(w.y - (n.y + pinOffset(n, k, side == 0)));
        float dd = std::max(std::min(std::fabs(w.x - px), std::fabs(w.x - sx)), dy);
        // BR.patch-io: of a frame socket's two pins the one not meant is a hair farther.
        if ((n.kind == NodeKind::Terminal || (n.group && n.groupOpen)) && (side == 0) != wantInput) dd += 1e-3f / std::max(s, 1e-6f);
        // TX.orbit-ports: where the port is drawn now — its disc, and a few px around it outside the block (inside the
        // block's outline a press is the block's unless it is on the disc: far out a port is a dot on the block's edge).
        if (portOrbits(n, k, side == 0)) {
          const graph::Point2 at = portWorld(i, static_cast<uint32_t>(k), side == 0);
          dd = std::max(std::fabs(w.x - at.x), std::fabs(w.y - at.y));
          const float us = tree() ? tree()->scale() : 1.0f;
          const float disc = circuit::kOrbitPortR * n.scale + 1.0f / std::max(s, 1e-6f);
          const float around = (std::max(circuit::kOrbitPortR * n.scale * s, 2.0f * us) + 3.0f * us) / std::max(s, 1e-6f);
          const float portReach = circuit::outlineDistance(n.outline, w) > 0.0f ? std::max(disc, around) : disc;
          if (dd <= std::min(nodeReach, portReach) && dd <= bestD) {
            bestD = dd;
            best = {i, static_cast<uint32_t>(k), side == 0};
          }
          continue;
        }
        if (dd <= bestD && dd <= nodeReach) {
          bestD = dd;
          best = {i, static_cast<uint32_t>(k), side == 0};
        }
      }
    }
  }
  return best;
}

uint32_t ProjectCanvas::nodeAt(Vec2 d) const {
  const ProjectPatch& pp = view_.patch();
  const graph::Point2 w = toWorld(d);
  // TX.block-drag: a device block smaller than kMinHitPx across is hit as if it were that size (centred on it).
  const float minW = kMinHitPx * (tree() ? tree()->scale() : 1.0f) / std::max(deviceScale(), 1e-6f);
  if (const uint32_t cb = columnBandAt(d); cb != kNone) {  // CI.2: the column covers what is under it
    for (const uint32_t i : {pp.bands[cb].mixer, pp.bands[cb].output}) {
      if (i == kNone || !shownNode(pp.nodes[i])) continue;
      const Node& n = pp.nodes[i];
      const float x = w.x - columnDx_;
      if (x >= n.x && x <= n.x + n.w && w.y >= n.y && w.y <= n.y + n.h) return i;
    }
    return kNone;
  }
  for (uint32_t i = static_cast<uint32_t>(pp.nodes.size()); i-- > 0;) {
    const Node& n = pp.nodes[i];
    if (!shownNode(n) || n.kind == NodeKind::Terminal || n.kind == NodeKind::Input || n.kind == NodeKind::AudioIn ||
        n.kind == NodeKind::Strip) continue;  // TL.1; BR.patch-io: sockets only (RT.3: audioInAt); BR22.B: a strip's plate is its group
    if (view().zoom < n.minZoom) continue;  // MX.11: in a circuit area too small to edit
    float x0 = n.x, x1 = n.x + n.w, y0 = n.y, y1 = n.y + n.h;
    if (n.kind == NodeKind::Device) {
      if (n.w < minW) x0 = n.x + (n.w - minW) * 0.5f, x1 = x0 + minW;
      if (n.h < minW) y0 = n.y + (n.h - minW) * 0.5f, y1 = y0 + minW;
    }
    if (!(w.x >= x0 && w.x <= x1 && w.y >= y0 && w.y <= y1)) continue;
    // SM.9: a round (circle or oval) block is its outline: its rect's corners are not the block (a unit of slack).
    if (n.kind == NodeKind::Device && n.outline.round && n.outline.valid() && circuit::outlineDistance(n.outline, w) > 1.0f) continue;
    return i;
  }
  return kNone;
}

bool ProjectCanvas::overOtherTarget(Vec2 d, uint32_t node) const {
  if (const FaceParamHit fh = faceParamAt(d); !fh.param.empty() && fh.node < view_.scene().modelNode.size())
    return view_.scene().modelNode[fh.node] != node;
  const PinHit pin = pinAt(d);
  return pin.valid() && pin.input && pin.node != node;
}

uint32_t ProjectCanvas::areaAt(graph::Point2 w, uint32_t skip) const {
  const ProjectPatch& pp = view_.patch();
  const double zoom = view().zoom;
  uint32_t at = kNone;
  for (uint32_t i = 0; i < pp.nodes.size(); ++i) {
    const Node& n = pp.nodes[i];
    if (!n.circuit || n.folded || i == skip || insideNode(pp, i, skip) || zoom < n.minZoom ||
        zoom * static_cast<double>(n.areaScale) < static_cast<double>(metrics::kAreaEditZoom))
      continue;
    if (w.x >= n.areaX && w.x <= n.areaX + n.areaW && w.y >= n.areaY && w.y <= n.areaY + n.areaH) at = i;
  }
  return at;
}

// CB.1 / MX.18: whether a press at `d`, over model node `node` (kNone: none), is a press on the cables there — empty
// canvas, a lane, an opened group's inside, and the inside of a circuit area from the zoom where it is edited (the
// node is then the module whose face holds the area; ONE rule for every interior, at any depth: areaAt).
bool ProjectCanvas::cablesUnder(uint32_t node, Vec2 d) const {
  if (node == kNone) return true;
  const ProjectPatch& pp = view_.patch();
  if (node >= pp.nodes.size()) return false;
  const Node& n = pp.nodes[node];
  if (n.kind == NodeKind::Lane || (n.group && n.groupOpen)) return true;
  return n.circuit && areaAt(toWorld(d)) == node;
}

bool ProjectCanvas::capsuleTitleAt(const Node& n, Vec2 d) const {
  // Zoomed out, the strip keeps a height that can be hit (at most half the frame).
  const float minH = kMinHitPx * (tree() ? tree()->scale() : 1.0f) / std::max(deviceScale(), 1e-6f);
  return toWorld(d).y < n.y + std::max(metrics::kCapsuleTitle, std::min(minH, 0.5f * n.h));
}

bool ProjectCanvas::interiorAt(uint32_t node, Vec2 d) const {
  const ProjectPatch& pp = view_.patch();
  if (node >= pp.nodes.size()) return false;
  const Node& n = pp.nodes[node];
  if (n.group && n.groupOpen) return !capsuleTitleAt(n, d);
  return n.circuit && areaAt(toWorld(d)) == node;
}

uint32_t ProjectCanvas::wireDropAt(Vec2 d) const {
  const uint32_t n = nodeAt(d);
  if (n == kNone) return kNone;
  const Node& nd = view_.patch().nodes[n];
  return nd.kind == NodeKind::Device && nd.group && nd.groupOpen ? kNone : n;  // (its contents are hit before it)
}

uint32_t ProjectCanvas::mixerAt(Vec2 d) const {
  const std::vector<Node>& nodes = view_.patch().nodes;
  auto mixer = [&](uint32_t n) { return n < nodes.size() && nodes[n].kind == NodeKind::Mixer; };
  if (const PinHit pin = pinAt(d); pin.valid() && pin.input && mixer(pin.node)) return pin.node;
  const uint32_t n = nodeAt(d);
  return mixer(n) ? n : kNone;
}

uint32_t ProjectCanvas::audioInAt(Vec2 d) const {
  const ProjectPatch& pp = view_.patch();
  if (pp.scoped || view_.embedded()) return kNone;
  const graph::Point2 w = toWorld(d);
  const float reach = 4.0f * (tree() ? tree()->scale() : 1.0f) / std::max(deviceScale(), 1e-6f);
  for (uint32_t bi = 0; bi < pp.bands.size(); ++bi) {
    const Band& b = pp.bands[bi];
    if (b.audioIn == kNone || bandLifted(bi)) continue;
    const Node& n = pp.nodes[b.audioIn];
    if (n.folded) continue;
    const float dy = bandNow(bi).y1 - (b.y + b.h);  // (a band being dragged: where it is drawn)
    // Its chip, and its socket's ring at the chip's left edge.
    if (w.x >= n.x - 2.0f * reach && w.x <= n.x + n.w + reach && w.y >= n.y + dy - reach && w.y <= n.y + dy + n.h + reach) return b.audioIn;
  }
  return kNone;
}

uint32_t ProjectCanvas::bandAt(Vec2 d) const {
  const ProjectPatch& pp = view_.patch();
  const graph::Point2 w = toWorld(d);
  for (uint32_t i = static_cast<uint32_t>(pp.bands.size()); i-- > 0;) {
    const Band& b = pp.bands[i];
    if (w.y >= b.y && w.y <= b.y + b.h && w.x >= b.x0 - 8.0f) return i;
  }
  return kNone;
}

bool ProjectCanvas::columnNode(uint32_t node) const noexcept {
  const ProjectPatch& pp = view_.patch();
  return pp.mixerColumn && node < pp.nodes.size() && (pp.nodes[node].kind == NodeKind::Mixer || pp.nodes[node].kind == NodeKind::Output);
}

uint32_t ProjectCanvas::columnBandAt(Vec2 d) const {
  const ProjectPatch& pp = view_.patch();
  if (!pp.mixerColumn) return kNone;
  const graph::Point2 w = toWorld(d);
  for (uint32_t i = 0; i < pp.bands.size(); ++i) {
    const Band& b = pp.bands[i];
    if (w.x >= b.headX0 + columnDx_ && w.x <= b.headX1 + columnDx_ && w.y >= b.y && w.y <= b.y + b.h) return i;
  }
  return kNone;
}

uint32_t ProjectCanvas::scenePin(uint32_t node, uint32_t port, bool input) const noexcept {
  const ProjectPatch& pp = view_.patch();
  const ProjectScene& ps = view_.scene();
  if (node >= pp.nodes.size() || node >= ps.sceneNode.size() || ps.sceneNode[node] == kNone || !scene()) return kNone;
  const circuit::SceneNode& sn = scene()->nodes[ps.sceneNode[node]];
  const uint32_t k = input ? port : static_cast<uint32_t>(pp.nodes[node].inputs.size()) + port;
  return k < sn.pinCount ? sn.firstPin + k : kNone;
}

graph::Point2 ProjectCanvas::portWorld(uint32_t node, uint32_t port, bool input) const noexcept {
  const ProjectPatch& pp = view_.patch();
  if (node >= pp.nodes.size()) return {};
  const Node& n = pp.nodes[node];
  if (n.kind == NodeKind::Lane && !input && port == 0 && n.band < pp.bands.size() && pp.bands[n.band].input != kNone)
    return outPortPoint(pp.nodes[pp.bands[n.band].input], 0);  // BR22.B: its own signal leaves by the band's input jack
  if (portOrbits(n, port, input))
    if (const uint32_t p = scenePin(node, port, input); p != kNone && pinOrbits(p)) return pinPoint(p);
  graph::Point2 at = input ? inPortPoint(n, port) : outPortPoint(n, port);
  if (columnNode(node)) at.x += columnDx_;  // CI.2
  return at;
}

// TX.orbit-ports: a Port drag's step: the held port at the pointer's direction from its block's centre.
bool ProjectCanvas::portSlide(Vec2 pos) {
  const ProjectPatch& pp = view_.patch();
  if (portPin_ == kNone || !port_.valid() || port_.node >= pp.nodes.size()) return false;
  const graph::Point2 c = pp.nodes[port_.node].outline.centre(), w = toWorld(pos);
  if (std::hypot(w.x - c.x, w.y - c.y) < 1e-3f) return false;
  portAngle_ = circuit::wrapAngle(std::atan2(w.y - c.y, w.x - c.x));
  portMoved_ = true;
  setPortAngle(portPin_, portAngle_);
  return true;
}

// ---- painting -------------------------------------------------------------------------------------------------------

// TH.2 (Theme::Style::frame): a capsule's ornament over its frame. Toothed (Cream Board): an inner line and a row of
// teeth hanging under the title strip. Ornate (Mandala Tiles): a tile border — an inner line, teeth along the top and
// bottom inside it, a square stud in each corner. One triangle per tooth (≈ width / 12 units of them).
// TH.3 (Theme::Style::trim Hazard, the mock C): a block of diagonal hazard stripes, `ink` on a dark ground, clipped to
// `r`. One ground quad and one parallelogram (two triangles) per stripe: ≈ width / (2 · stripe) of them.
static void paintHazard(ui::DrawList& dl, const Rect& r, float stripe, ui::Rgba ink, ui::Rgba ground) {
  const float h = r.y1 - r.y0;
  if (r.x1 - r.x0 < 2.0f * stripe || h < 2.0f) return;
  dl.addRectFilled(r, ground);
  dl.pushClip(r);
  for (float x = r.x0 - h; x < r.x1; x += 2.0f * stripe) {
    const ui::Vec2 a{x, r.y1}, b{x + stripe, r.y1}, c{x + stripe + h, r.y0}, d{x + h, r.y0};
    dl.addTriangleFilled(a, b, c, ink);
    dl.addTriangleFilled(a, c, d, ink);
  }
  dl.popClip();
}

// TH.3 (Theme::Style::collapsed Medallion, the mock D): a closed group drawn as a medallion tile in its body instead of
// its miniature — a square tile, teeth pointing in along its four sides, an inner frame and a hexagram rosette in the
// middle. ≈ 4 · side / pitch teeth + 2 triangles + a few rings: a few hundred vertices, like the miniature it replaces.
static void paintMedallion(ui::DrawList& dl, const Rect& body, float s, ui::Rgba tile, ui::Rgba ink, ui::Rgba accent) {
  const float side = std::floor(std::min(body.x1 - body.x0, body.y1 - body.y0));
  if (side < 16.0f) return;
  const float cx = std::round((body.x0 + body.x1) * 0.5f), cy = std::round((body.y0 + body.y1) * 0.5f);
  const Rect t{cx - side * 0.5f, cy - side * 0.5f, cx + side * 0.5f, cy + side * 0.5f};
  dl.addRectFilled(t, tile);
  const float lw = std::max(1.0f, std::round(s * 1.5f));
  dl.addRectStroke(t, ink, lw);
  const float in = std::round(side * 0.08f);
  const Rect f{t.x0 + in, t.y0 + in, t.x1 - in, t.y1 - in};
  const float pitch = std::max(4.0f, (f.x1 - f.x0) / std::max(3.0f, std::round((f.x1 - f.x0) / (8.0f * std::max(s, 0.5f))))), tooth = pitch * 0.5f;
  for (float x = f.x0; x + pitch <= f.x1 + 0.5f; x += pitch) {  // teeth along the top and bottom, pointing in
    dl.addTriangleFilled({x, f.y0}, {x + pitch, f.y0}, {x + pitch * 0.5f, f.y0 + tooth}, accent);
    dl.addTriangleFilled({x, f.y1}, {x + pitch * 0.5f, f.y1 - tooth}, {x + pitch, f.y1}, accent);
  }
  for (float y = f.y0; y + pitch <= f.y1 + 0.5f; y += pitch) {  // and down the sides
    dl.addTriangleFilled({f.x0, y}, {f.x0 + tooth, y + pitch * 0.5f}, {f.x0, y + pitch}, accent);
    dl.addTriangleFilled({f.x1, y}, {f.x1, y + pitch}, {f.x1 - tooth, y + pitch * 0.5f}, accent);
  }
  const float in2 = in + tooth + std::round(side * 0.05f);
  dl.addRectStroke({t.x0 + in2, t.y0 + in2, t.x1 - in2, t.y1 - in2}, ink, lw);
  // The rosette: a hexagram (two triangles) over a disc, a hub.
  const float R = (side * 0.5f - in2) * 0.78f;
  constexpr float kPi = 3.14159265f;
  auto at = [&](float a) { return ui::Vec2{cx + R * std::cos(a), cy + R * std::sin(a)}; };
  dl.addCircleFilled({cx, cy}, R * 1.02f, ink);
  dl.addTriangleFilled(at(-kPi / 2), at(-kPi / 2 + 2 * kPi / 3), at(-kPi / 2 + 4 * kPi / 3), accent);
  dl.addTriangleFilled(at(kPi / 2), at(kPi / 2 + 2 * kPi / 3), at(kPi / 2 + 4 * kPi / 3), ui::lerp(accent, tile, 0.35f));
  dl.addCircleFilled({cx, cy}, R * 0.22f, ink);
  dl.addCircleFilled({cx, cy}, R * 0.1f, tile);
}

static void paintFrameOrnament(ui::DrawList& dl, const Rect& r, float rad, float stripH, float s, float sw, ui::Rgba accent,
                               bool active, ui::Theme::FrameStyle style) {
  const ui::Rgba ink = ui::mulAlpha(accent, active ? 0.9f : 0.4f);
  const float in = std::round(5.0f * s);
  const Rect inner{r.x0 + in, r.y0 + in, r.x1 - in, r.y1 - in};
  if (inner.x1 - inner.x0 < 4.0f * in || inner.y1 - inner.y0 < 4.0f * in) return;
  dl.addRoundedRectStroke(inner, std::max(0.0f, rad - in), ink, sw);
  const float pitch = 12.0f * s, tooth = 5.0f * s;
  auto row = [&](float y, float dir) {  // teeth along y, pointing down (dir 1) or up (-1)
    const float x0 = inner.x0 + std::max(rad, in), x1 = inner.x1 - std::max(rad, in);
    for (float x = x0; x + pitch <= x1 + 0.5f; x += pitch)
      dl.addTriangleFilled({x + 0.15f * pitch, y}, {x + 0.85f * pitch, y}, {x + 0.5f * pitch, y + dir * tooth}, ink);
  };
  if (style == ui::Theme::FrameStyle::Toothed) {
    row(std::min(r.y1 - in, r.y0 + std::max(stripH, in)), 1.0f);
    return;
  }
  row(inner.y0 + std::max(stripH - in, 0.0f), 1.0f);
  row(inner.y1, -1.0f);
  const float stud = std::round(4.0f * s);
  for (const ui::Vec2 c : {ui::Vec2{inner.x0, inner.y0}, ui::Vec2{inner.x1, inner.y0}, ui::Vec2{inner.x0, inner.y1}, ui::Vec2{inner.x1, inner.y1}})
    dl.addRectFilled({c.x - stud, c.y - stud, c.x + stud, c.y + stud}, ink);
}

// CI.1: a folded band as an arrangement track: a bare lane's row (its lane is paintLanes'), and right of it the header —
// the track colour's title row (fold triangle, automation toggle, name) over the header's surface, as TrackHeader's.
void ProjectCanvas::paintFoldedHeader(ui::PaintContext& ctx, uint32_t bi, bool dim, float shift, bool placed) {
  const ui::Theme& th = *ctx.res.theme;
  const Band& b = view_.patch().bands[bi];
  ui::DrawList& dl = ctx.dl;
  const float s = deviceScale(), us = ctx.scale.factor;
  WorldRect br = bandNow(bi);
  if (placed) br = {b.x0, b.y, b.x1, b.y + br.y1 - br.y0};
  const float dx = br.x0 - b.x0 + shift, dy = br.y0 - b.y;
  const Rgba col = dim ? ui::lerp(th.surface.panel, ui::hex(b.colour), 0.35f) : ui::hex(b.colour);
  const Rgba ink = ui::rgba(18, 18, 18);
  if (!(b.laneH > 0.0f)) {  // a group's row: no lane, the arrangement's empty one
    const ProjectPatch& pp = view_.patch();
    if (b.folded) dl.addRectFilled(snapRect(deviceRect(pp.laneX0 + dx - shift, br.y0, pp.laneX1 - pp.laneX0, b.h)), th.arrangement.lane);
  }
  const Rect h = snapRect(deviceRect(b.headX0 + dx, br.y0, b.headX1 - b.headX0, br.y1 - br.y0));
  const bool picked = view_.trackPicked(b.track);  // BR25.B: marked as its header in the arrangement is
  const auto mark = [&] {
    if (picked) selected_track::bar(dl, th, toIRect(h), ctx.scale);
  };
  dl.addRectFilled(h, picked ? selected_track::body(th, th.surface.panel) : th.surface.panel);
  const float titleH = std::min(h.y1 - h.y0, std::round(metrics::kTitle * s));
  dl.addRectFilled({h.x0, h.y0, h.x1, h.y0 + titleH}, col);
  dl.addRectStroke(h, th.arrangement.separator, std::max(1.0f, std::round(us)));
  const bool buttons = metrics::kTitle * s >= 8.0f;
  const bool toggle = buttons && b.folded && b.laneH > 0.0f && view_.laneSurface() != nullptr;  // (unfolded: in its title strip)
  if (buttons) {
    LaneRect fr = foldButtonRect(b);
    if (!b.folded) fr = {b.headX0 + 5.0f, b.y + 4.0f, b.headX0 + 17.0f, b.y + 16.0f};
    const Rect f = deviceRect(fr.x0 + dx, fr.y0 + dy, fr.x1 - fr.x0, fr.y1 - fr.y0);
    const float cx = (f.x0 + f.x1) * 0.5f, cy = (f.y0 + f.y1) * 0.5f, hr = (f.x1 - f.x0) * 0.3f;
    if (b.folded) dl.addTriangleFilled({cx - hr * 0.6f, cy - hr}, {cx + hr * 0.8f, cy}, {cx - hr * 0.6f, cy + hr}, ink);
    else dl.addTriangleFilled({cx - hr, cy - hr * 0.6f}, {cx + hr, cy - hr * 0.6f}, {cx, cy + hr * 0.8f}, ink);
  }
  if (toggle) {
    const LaneRect ar = subLaneButtonRect(b);
    const Rect a = snapRect(deviceRect(ar.x0 + dx, ar.y0 + dy, ar.x1 - ar.x0, ar.y1 - ar.y0));
    const float lw = std::max(1.0f, std::round(1.25f * us)), w = a.x1 - a.x0, g = a.y1 - a.y0;
    if (b.subH > 0.0f) dl.addRoundedRectFilled(a, 2.0f * us, ui::withAlpha(ink, 70));
    dl.addRoundedRectStroke(a, 2.0f * us, ui::withAlpha(ink, 150), lw);
    const ui::Vec2 pts[3] = {{a.x0 + w * 0.2f, a.y0 + g * 0.72f}, {a.x0 + w * 0.5f, a.y0 + g * 0.32f}, {a.x0 + w * 0.8f, a.y0 + g * 0.55f}};
    ui::smoothPolyline(dl, pts, 3, ink, lw);
  }
  if (ctx.res.uiFonts == nullptr || ctx.res.text == nullptr) return mark();
  // The name stays readable zoomed out: over the header's whole height once the title row is too thin for it.
  const ui::FontId font = ctx.res.uiFonts->small;
  const auto px = static_cast<float>(ctx.res.text->metrics(font).pixelSize);
  const float x = h.x0 + std::round((toggle ? 36.0f : buttons ? 21.0f : 4.0f) * (buttons ? s : us));
  if (h.y1 - h.y0 < px + 2.0f || h.x1 - x < 12.0f * us) return mark();
  if (titleH < px + 2.0f) dl.addRectFilled({h.x0, h.y0, h.x1, h.y0 + px + 2.0f}, col);
  std::string label = b.name;
  if (!b.active) label += "  (deactivated)";
  paint::text(ctx, font, toIRect({x, h.y0, h.x1 - 3.0f * us, h.y0 + std::max(titleH, px + 2.0f)}), label, ink, ui::TextAlign::Left);
  mark();
}

// CI.2: the header column, over the lanes and (at the canvas's right edge) over the blocks it covers: an unfolded band's
// part in the pass of its mixer's layer, right under it; any other in its band's pass.
void ProjectCanvas::paintMixerColumn(ui::PaintContext& ctx) {
  const ProjectPatch& pp = view_.patch();
  const uint8_t layer = paintLayer();
  const float top = static_cast<float>(ctx.clip.y), bottom = static_cast<float>(ctx.clip.bottom());
  for (uint32_t bi = 0; bi < pp.bands.size(); ++bi) {
    const Band& b = pp.bands[bi];
    const uint8_t mixer = !b.folded && b.mixer != kNone ? liftLayerOf(b.mixer) : uint8_t{0};
    const bool placed = mixer >= kShiftLayer0;
    if ((placed ? mixer : bandLifted(bi) ? uint8_t{1} : uint8_t{0}) != layer) continue;
    const WorldRect br = bandNow(bi);
    const Rect r = deviceRect(b.headX0, placed ? b.y : br.y0, b.headX1 - b.headX0, br.y1 - br.y0);
    if (r.y1 < top || r.y0 > bottom) continue;
    const doc::Track* t = view_.bandTrack(bi);
    paintFoldedHeader(ctx, bi, !b.active || (t != nullptr && t->mixer.mute), placed ? 0.0f : columnDx_, placed);
  }
}

void ProjectCanvas::paintUnderlay(ui::PaintContext& ctx) {
  // TH.1: the band strips and capsules sit on the theme's ground: their text takes the chrome text tokens.
  const ui::Theme& th = *ctx.res.theme;
  const ProjectPatch& pp = view_.patch();
  ui::DrawList& dl = ctx.dl;
  const ui::IRect clip = ui::intersect(ctx.clip, rect());
  // MX.18: a rooted model is the inside of a circuit area that covers the canvas: its plate (the circuit element's
  // colour: panel/circuit_element.cpp).
  if (pp.rooted && !clip.empty() && paintLayer() == 0) dl.addRectFilled(clip.toRect(), ui::lerp(th.face.body, th.circuit.background, 0.75f));
  const float s = deviceScale();
  const float us = ctx.scale.factor;
  const float bar = std::max(2.0f, std::round(3.0f * us));
  // Group containers first (outer before inner), then the band strips. TX.groups: a scoped canvas (a group's panel)
  // has no bands to draw.
  // TX.block-drag: the lifted pass draws only the parts of what is dragged (a band by its title, opened frames, capsules).
  // TX.drag-grow: a shift layer's pass the parts of its nodes; the strips and containers are drawn where a drag has grown
  // and shifted them (bandNow / containerNow), in the scene's pass.
  const uint8_t layer = paintLayer();
  const bool liftPass = layer != 0;
  for (const Band& b : pp.bands) {
    if (pp.scoped || liftPass) break;
    if (b.kind != doc::TrackKind::Group) continue;
    const WorldRect cr = containerNow(static_cast<uint32_t>(&b - pp.bands.data()));
    const Rect r = snapRect(deviceRect(cr.x0, cr.y0, cr.x1 - cr.x0, cr.y1 - cr.y0));
    if (!overlaps(r, clip)) continue;
    const Rgba col = ui::hex(b.colour);
    dl.addRectFilled(r, ui::lerp(th.circuit.background, col, b.active ? 0.07f : 0.03f));
    dl.addRectStroke(r, ui::mulAlpha(col, b.active ? 0.8f : 0.35f), std::max(1.0f, std::round(us)));
  }
  const bool names = ctx.res.uiFonts != nullptr && ctx.res.text != nullptr;
  const bool autoToggle = !pp.scoped && !view_.embedded() && view_.laneSurface() != nullptr;
  const bool hazardTrim = th.style.trim == ui::Theme::TrimStyle::Hazard;  // SW.U3 (read once per paint)
  for (const Band& b : pp.bands) {
    if (pp.scoped) break;
    if ((bandLifted(static_cast<uint32_t>(&b - pp.bands.data())) ? 1 : 0) != layer) continue;
    const WorldRect br = bandNow(static_cast<uint32_t>(&b - pp.bands.data()));
    const Rect r = snapRect(deviceRect(br.x0, br.y0, br.x1 - br.x0, br.y1 - br.y0));
    if (!overlaps(r, clip)) continue;
    const Rgba col = ui::hex(b.colour);
    const doc::Track* t = view_.bandTrack(static_cast<uint32_t>(&b - pp.bands.data()));
    const bool dim = !b.active || (t != nullptr && t->mixer.mute);
    // M4 review L13: the track's own colour, lighter (a grey blend of a dark colour read as mud): the body a light
    // alpha of it, the title strip a stronger one.
    const float stripH = metrics::kTitle * s;
    if (b.folded && b.headX1 > b.headX0) {
      if (!pp.mixerColumn) paintFoldedHeader(ctx, static_cast<uint32_t>(&b - pp.bands.data()), dim);
      continue;
    }
    dl.addRectFilled(r, ui::lerp(th.circuit.background, col, dim ? 0.05f : 0.15f));
    const bool picked = !pp.mixerColumn && view_.trackPicked(b.track);  // BR25.B (with the column its header there is marked)
    const Rect strip{r.x0, r.y0, r.x1, std::min(r.y1, std::round(r.y0 + stripH))};
    const Rgba ground = ui::lerp(th.circuit.background, col, dim ? 0.05f : 0.30f);
    if (!dim || picked) dl.addRectFilled(strip, picked ? selected_track::body(th, ground) : ground);
    dl.addRectFilled({r.x0, r.y0, r.x0 + bar, r.y1}, dim ? ui::mulAlpha(col, 0.4f) : col);
    if (picked) selected_track::bar(dl, th, toIRect(strip), ctx.scale);
    // The name in the title strip, at every zoom where the strip is readable (the overview's labels).
    if (names) {
      const ui::FontId font = ctx.res.uiFonts->small;
      const auto px = static_cast<float>(ctx.res.text->metrics(font).pixelSize);
      // TMM.13-fix2 (MM review "UI and aesthetic" 3): only where the strip holds the name; thinner (zoomed out) the name
      // is a pill drawn over the band's blocks (paintOverlay), not text running down under its lane window.
      if ((stripH >= px + 2.0f || lod() == Lod::Near) && r.y1 - r.y0 >= px + 2.0f) {
        const float h = std::clamp(stripH, px + 2.0f, r.y1 - r.y0);
        // TL.1: the fold triangle before the name; TL.2: and the automation toggle (with an arrangement to edit in).
        const float fold = std::round((autoToggle ? 28.0f : 14.0f) * s);
        const ui::IRect box{static_cast<int32_t>(r.x0 + bar + 6.0f + fold), static_cast<int32_t>(r.y0),
                            static_cast<int32_t>(std::min(r.x1 - r.x0 - bar - 10.0f - fold, 360.0f * us)), static_cast<int32_t>(h)};
        std::string label = b.name;
        if (!b.active) label += "  (deactivated)";
        int32_t adv = paint::text(ctx, font, box, label, dim ? th.text.disabled : th.text.primary, ui::TextAlign::Left);
        if (!b.linkedNames.empty()) {  // CV.2: what its cables reach that is not shown (the band's menu shows them)
          const auto gap = static_cast<int32_t>(std::round(14.0f * us));
          const ui::IRect more{box.x + adv + gap, box.y, static_cast<int32_t>(r.x1 - 10.0f * us) - box.x - adv - gap, box.h};
          if (more.w > static_cast<int32_t>(40.0f * us))
            adv += gap + paint::text(ctx, font, more, "cabled with " + b.linkedNames + " (not shown)", th.text.disabled, ui::TextAlign::Left);
        }
        // SW.U3 (TH.3 leftover, trim Hazard: the mock C's band headers): a hazard block after the track's name.
        if (hazardTrim && adv > 0 && stripH >= 8.0f) {
          const float x0 = static_cast<float>(box.x + adv) + std::round(10.0f * us), w = std::round(56.0f * s);
          const float inset = std::round(stripH * 0.22f);
          if (x0 + w <= r.x1 - 4.0f * us)
            paintHazard(dl, snapRect({x0, r.y0 + inset, x0 + w, r.y0 + stripH - inset}), std::max(2.0f, 5.0f * s),
                        ui::mulAlpha(th.accent.primary, dim ? 0.45f : 1.0f), ui::lerp(th.circuit.background, ui::rgba(0, 0, 0), 0.5f));
        }
      }
    }
    // SW.U3 (TH.3 leftover): the separator above the master as a hazard strip across the gap over its band.
    if (hazardTrim && b.kind == doc::TrackKind::Master) {
      const float gap = metrics::kBandGap * s;
      paintHazard(dl, snapRect({r.x0, r.y0 - gap * 0.85f, r.x1, r.y0 - gap * 0.15f}), std::max(2.0f, 4.0f * s), th.accent.primary,
                  ui::lerp(th.circuit.background, ui::rgba(0, 0, 0), 0.5f));
    }
    // TL.1: the fold triangle (down: the circuit shown; right: folded to the title strip and the lane).
    if (!pp.scoped && !view_.embedded() && stripH >= 8.0f) {
      const LaneRect fr = ProjectCanvas::foldButtonRect(b);
      const float dyb = br.y0 - b.y;
      const Rect f = deviceRect(fr.x0, fr.y0 + dyb, fr.x1 - fr.x0, fr.y1 - fr.y0);
      const float cx = (f.x0 + f.x1) * 0.5f, cy = (f.y0 + f.y1) * 0.5f, hr = (f.x1 - f.x0) * 0.3f;
      const Rgba ink = dim ? th.text.disabled : th.text.primary;
      if (b.folded) dl.addTriangleFilled({cx - hr * 0.6f, cy - hr}, {cx + hr * 0.8f, cy}, {cx - hr * 0.6f, cy + hr}, ink);
      else dl.addTriangleFilled({cx - hr, cy - hr * 0.6f}, {cx + hr, cy - hr * 0.6f}, {cx, cy + hr * 0.8f}, ink);
      // TL.2: the automation toggle — a small envelope (a ramp with a breakpoint); lit while the sub-lanes show.
      if (autoToggle && b.laneH > 0.0f) {
        const LaneRect ar = ProjectCanvas::subLaneButtonRect(b);
        const Rect a = snapRect(deviceRect(ar.x0, ar.y0 + dyb, ar.x1 - ar.x0, ar.y1 - ar.y0));
        const bool on = b.subH > 0.0f;
        const float lw = std::max(1.0f, std::round(1.25f * us));
        if (on) dl.addRoundedRectFilled(a, 2.0f * us, ui::mulAlpha(th.automation.line, 0.30f));
        dl.addRoundedRectStroke(a, 2.0f * us, ui::mulAlpha(on ? th.automation.line : ink, on ? 0.9f : 0.45f), lw);
        const float w = a.x1 - a.x0, hgt = a.y1 - a.y0;
        const ui::Vec2 p0{a.x0 + w * 0.2f, a.y0 + hgt * 0.72f}, p1{a.x0 + w * 0.5f, a.y0 + hgt * 0.32f}, p2{a.x0 + w * 0.8f, a.y0 + hgt * 0.55f};
        const Rgba lc = on ? th.automation.line : ink;
        const ui::Vec2 pts[3] = {p0, p1, p2};
        ui::smoothPolyline(dl, pts, 3, lc, lw);
        dl.addCircleFilled(p1, std::max(1.5f, 1.6f * us), lc);
      }
    }
  }
  // TL.1: the bands' lanes (the track's timeline; under the blocks and the cables).
  paintLanes(ctx, *this, view_);
  if (!liftPass) paintLanePorts(ctx);
  if (pp.mixerColumn) paintMixerColumn(ctx);  // CI.2
  // FD.11: the lane tabs' page stacks, under the blocks (and the cables) they belong to; FD.13: those in an opened
  // capsule after it (over its body), below.
  if (lod() != Lod::Far) paintLaneTabs(ctx, kNone);
  // Expanded devices: the frame their atoms are drawn in.
  for (const Node& n : pp.nodes) {
    if (n.kind != NodeKind::Device || !n.expanded || n.folded) continue;
    if (liftLayerOf(static_cast<uint32_t>(&n - pp.nodes.data())) != layer) continue;
    if (n.band < pp.bands.size() && view_.scene().sceneNode.size() > 0) {
      const uint32_t mi = static_cast<uint32_t>(&n - pp.nodes.data());
      if (view_.scene().sceneNode[mi] != kNone) continue;  // not opened (no inner scene)
    }
    const Rect r = snapRect(deviceRect(n.x, n.y, n.w, n.h));
    if (!overlaps(r, clip)) continue;
    // T5.x-circuit-chain: the frame is a labelled boundary with the kind's accent (as in the track circuit view).
    const Rgba accent = n.instrument ? th.accent.primary : th.circuit.wireAudio;
    const float stripH = std::round(16.0f * s);
    dl.addRectFilled(r, ui::lerp(th.circuit.background, th.circuit.subcircuitFill, 0.5f));
    dl.addRectFilled({r.x0, r.y0, r.x1, r.y0 + stripH}, ui::lerp(th.circuit.background, accent, 0.22f));
    dl.addRectStroke(r, ui::mulAlpha(accent, 0.9f), std::max(1.0f, std::round(circuit::strokeWidth(s))));
    dl.addRectFilled({r.x0, r.y0, r.x0 + bar, r.y1}, accent);
    if (names) {
      const ui::FontId font = ctx.res.uiFonts->small;
      const auto px = static_cast<float>(ctx.res.text->metrics(font).pixelSize);
      if (stripH >= px + 2.0f) {
        const ui::IRect box{static_cast<int32_t>(r.x0 + bar + 6.0f), static_cast<int32_t>(r.y0), static_cast<int32_t>(r.x1 - r.x0 - bar - 12.0f),
                            static_cast<int32_t>(stripH)};
        // T5.x-one-circuit: the kind after the name (as the Track-level view's boundaries had it).
        const int32_t adv = paint::text(ctx, font, box, n.title, th.text.primary, ui::TextAlign::Left);
        const int32_t gap = static_cast<int32_t>(std::round(10.0f * us));
        if (adv > 0 && adv + gap + 12 < box.w) {
          const char* kind = n.instrument ? "Instrument" : "Audio Effect";
          paint::text(ctx, font, {box.x + adv + gap, box.y, box.w - adv - gap, box.h}, kind, th.text.disabled, ui::TextAlign::Left);
        }
      } else if (r.x1 - r.x0 >= 28.0f * us) {  // zoomed out: the name in a pill at the frame's corner
        const float pad = std::round(3.0f * us), lh = std::round(px + 4.0f * us);
        const float x0 = r.x0 + bar + 1.0f;
        const ui::TextRun run = ctx.res.text->shapeTruncated(font, n.title, static_cast<int32_t>(r.x1 - x0 - 2.0f * pad - 4.0f));
        const Rect pb{x0, r.y0 + 1.0f, x0 + static_cast<float>(run.advance) + 2.0f * pad, r.y0 + 1.0f + lh};
        dl.addRoundedRectFilled(pb, 2.0f * us, ui::withAlpha(th.surface.sunken, 230));
        ui::TextSystem::drawRun(dl, run, {pb.x0 + pad, static_cast<float>(paint::capCentredBaseline(static_cast<int32_t>(pb.y0), static_cast<int32_t>(lh), static_cast<uint32_t>(px)))},
                                th.text.primary);
      }
    }
  }
  // TX.groups: opened groups' capsules (a rounded frame with its title strip; its contents are scene nodes over it).
  // GU.2: nested capsules come after their parent in the model, so each is drawn over the one it sits in. An instrument
  // group (the outermost group fed notes) is drawn as an instrument: the instruments' accent, a heavier frame, and its
  // kind and polyphony in the title strip ("Instrument · 16 voices") where a plain group shows its device count.
  const bool laneStacks = lod() != Lod::Far;
  const ui::Theme::FrameStyle frameStyle = th.style.frame;  // TH.2
  const bool hazard = th.style.trim == ui::Theme::TrimStyle::Hazard;  // TH.3
  for (const Node& n : pp.nodes) {
    if (!n.group || !n.groupOpen || n.folded) continue;
    if (liftLayerOf(static_cast<uint32_t>(&n - pp.nodes.data())) != layer) continue;
    const WorldRect fr = frameNow(static_cast<uint32_t>(&n - pp.nodes.data()));  // TX.drag-grow: grown by a drag
    const Rect r = snapRect(deviceRect(fr.x0, fr.y0, fr.x1 - fr.x0, fr.y1 - fr.y0));
    if (!overlaps(r, clip)) continue;
    const Rgba accent = n.instrument ? th.accent.primary : th.circuit.wireAudio;
    presetSlots_.erase(n.device.value);  // PS.1 (put back below where it is drawn)
    // TMM.13-fix2 (MM review "UI and aesthetic" 9: "a grouped capsule", the user's word): pill-round ends — a short
    // capsule is a true stadium, a tall one keeps a 28-unit radius so its contents stay inside the curve.
    // TH.2: a toothed board or an ornate tile has square-ish corners (Theme::Style::frame, read once above the loop).
    const float rad = frameStyle == ui::Theme::FrameStyle::Rounded ? std::min(std::round(28.0f * s), (r.y1 - r.y0) * 0.5f)
                      : frameStyle == ui::Theme::FrameStyle::Toothed ? std::min(std::round(8.0f * s), (r.y1 - r.y0) * 0.5f)
                                                                     : 0.0f;
    const float stripH = std::round(metrics::kCapsuleTitle * s);
    const float sw = std::max(1.0f, std::round(circuit::strokeWidth(s)));
    const bool sel = view_.selectedGroup() == n.device;
    // A nested capsule's body a step lighter than its parent's, so the levels read apart.
    uint32_t depth = 0;
    for (uint32_t c = n.capsule; c != kNone && c < pp.nodes.size() && depth < 16; c = pp.nodes[c].capsule) ++depth;
    // (TH.2: an ornate tile is the tile colour itself, not a tint of the ground.)
    const float body = frameStyle == ui::Theme::FrameStyle::Ornate ? 0.95f : std::min(0.6f + 0.12f * static_cast<float>(depth), 0.95f);
    dl.addRoundedRectFilled(r, rad, ui::lerp(th.circuit.background, th.circuit.subcircuitFill, n.active ? body : 0.3f));
    if (stripH >= 3.0f)
      dl.addRoundedRectFilled({r.x0, r.y0, r.x1, std::min(r.y1, r.y0 + std::max(stripH, rad))}, rad,
                              ui::lerp(th.circuit.background, accent, n.active ? (n.instrument ? 0.26f : 0.18f) : 0.08f));
    const float frame = n.instrument ? 1.5f * sw : sw;
    dl.addRoundedRectStroke(r, rad, sel ? th.circuit.selected : ui::mulAlpha(accent, n.active ? 0.9f : 0.4f), sel ? 2.0f * sw : frame);
    if (frameStyle != ui::Theme::FrameStyle::Rounded && s * 8.0f >= 3.0f) paintFrameOrnament(dl, r, rad, stripH, s, sw, accent, n.active, frameStyle);
    // TH.3: a hazard block at the title strip's right end, left of the panel button (where the strip has room).
    if (hazard && stripH >= 8.0f && r.x1 - r.x0 >= 260.0f * s) {
      // (clear of the strip's right-end buttons: the panel button and the group's lamp left of it)
      const float right = r.x1 - (std::max(10.0f, std::min(28.0f, n.h * 0.5f) * 0.6f) + 48.0f) * s, inset = std::round(stripH * 0.22f);
      paintHazard(dl, snapRect({right - 60.0f * s, r.y0 + inset, right, r.y0 + stripH - inset}), std::max(2.0f, 5.0f * s),
                  ui::mulAlpha(accent, n.active ? 1.0f : 0.45f), ui::lerp(th.circuit.background, ui::rgba(0, 0, 0), 0.5f));
    }
    // GU.5: the panel-window button at the title strip's right end (a small window glyph; lit while its window is open).
    if (stripH >= 12.0f && !view_.embedded()) {
      const LaneRect br = ProjectPatchView::panelButtonRect(n);
      const float ox = fr.x1 - (n.x + n.w), oy = fr.y0 - n.y;  // TX.drag-grow: at the grown frame's top-right
      const Rect b = snapRect(deviceRect(br.x0 + ox, br.y0 + oy, br.x1 - br.x0, br.y1 - br.y0));
      if (b.x0 > r.x0 + rad) {
        const bool on = view_.panelWindowOpen(n.device);
        const float bw = std::max(1.0f, std::round(us));
        const float inset = std::round((b.y1 - b.y0) * 0.2f);
        const Rect g{b.x0 + inset, b.y0 + inset, b.x1 - inset, b.y1 - inset};
        const ui::Rgba ink = on ? th.circuit.selected : ui::mulAlpha(th.text.primary, 0.85f);
        if (on) dl.addRoundedRectFilled(b, 3.0f * us, ui::mulAlpha(th.circuit.selected, 0.35f));
        dl.addRectStroke(g, ink, bw);
        dl.addRectFilled({g.x0, g.y0, g.x1, g.y0 + std::max(bw, std::round((g.y1 - g.y0) * 0.28f))}, ink);
      }
    }
    if (names && stripH >= 8.0f) {
      const ui::FontId font = ctx.res.uiFonts->small;
      const auto px = static_cast<float>(ctx.res.text->metrics(font).pixelSize);
      if (stripH >= px + 2.0f) {
        // (TH.2: a square-cornered frame keeps the title clear of its inner line.)
        const float tin = frameStyle == ui::Theme::FrameStyle::Rounded ? rad : std::max(rad, std::round(14.0f * s));
        const ui::IRect box{static_cast<int32_t>(r.x0 + tin), static_cast<int32_t>(r.y0), static_cast<int32_t>(r.x1 - r.x0 - 2.0f * tin),
                            static_cast<int32_t>(stripH)};
        int32_t adv = paint::text(ctx, font, box, n.title, th.text.primary, ui::TextAlign::Left);
        const int32_t gap = static_cast<int32_t>(std::round(10.0f * us));
        // PS.1: a built-in module's preset after its name (a click opens the list), clear of the strip's right-end buttons.
        if (adv > 0)
          if (const std::string preset = presetSlotText(view_.context(), n.device); !preset.empty()) {
            const int32_t x = box.x + adv + gap, right = static_cast<int32_t>(r.x1 - 72.0f * s);
            const int32_t want = ctx.res.text->measure(font, preset);
            if (x + want <= right) {
              paint::text(ctx, font, {x, box.y, want + 2, box.h}, preset, preset == "Presets" ? ui::lerp(th.text.disabled, th.text.primary, 0.5f) : accent,
                          ui::TextAlign::Left);
              presetSlots_[n.device.value] = {static_cast<float>(x) - 4.0f * us, r.y0, static_cast<float>(x + want) + 4.0f * us, r.y0 + stripH};
              adv += gap + want;
            }
          }
        const std::string count =
            n.instrument ? std::string("Instrument") + (n.voices == 1 ? " \xC2\xB7 mono" : n.voices > 1 ? " \xC2\xB7 " + std::to_string(n.voices) + " voices" : "")
                         : std::to_string(n.members.size()) + (n.members.size() == 1 ? " device" : " devices");
        if (adv > 0 && adv + gap + 12 < box.w)
          paint::text(ctx, font, {box.x + adv + gap, box.y, box.w - adv - gap, box.h}, count,
                      ui::lerp(th.text.disabled, th.text.primary, 0.85f), ui::TextAlign::Left);  // TMM.13-fix2: was 2.79:1
      }
    }
    // FD.13: the lane stacks of the modules in it, over its body (clipped under its title strip: laneClip).
    if (laneStacks) paintLaneTabs(ctx, static_cast<uint32_t>(&n - pp.nodes.data()));
  }
}

// T5.x-one-circuit: the device "Open in Circuit View" framed, outlined (its frame or block; inside a rack its box).
static void paintFocus(ui::PaintContext& ctx, const ProjectCanvas& c, const ProjectPatchView& v) {
  LaneRect r;
  if (!v.focusedDevice().valid() || !v.deviceWorldRect(v.focusedDevice(), r)) return;
  const uint32_t fn = v.patch().nodeOf(v.focusedDevice());
  if ((fn != kNone ? c.liftLayerOf(fn) : 0) != c.paintLayer()) return;  // TX.block-drag: with its block (TX.drag-grow: layer)
  const float us = ctx.scale.factor;
  const float t = std::max(2.0f, std::round(2.0f * us));
  const Rect d = snapRect(c.deviceRect(r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0));
  if (!overlaps(d, ui::intersect(ctx.clip, c.rect()))) return;
  ctx.dl.addRectStroke({d.x0 - t, d.y0 - t, d.x1 + t, d.y1 + t}, ctx.res.theme->circuit.selected, t);
}

// TX.block-drag: what is drawn over the blocks, once per pass of the canvas (lifting(): only the dragged blocks' parts).
void ProjectCanvas::paintNodeOverlay(ui::PaintContext& ctx) {
  const ui::Theme& th = *ctx.res.theme;
  const ProjectPatch& pp = view_.patch();
  const ProjectScene& ps = view_.scene();
  ui::DrawList& dl = ctx.dl;
  const ui::IRect clip = ui::intersect(ctx.clip, rect());
  const float s = deviceScale();
  const float us = ctx.scale.factor;
  const Lod level = lod();
  const uint8_t layer = paintLayer();  // TX.drag-grow: the pass's layer (0 the scene, 1 lifted, ≥ 2 shifted)
  const bool liftPass = layer != 0;
  auto mine = [&](const Node& n) { return liftLayerOf(static_cast<uint32_t>(&n - pp.nodes.data())) == layer; };
  // FD.12: the spread columns beside the front pages (over the cables that end on the module's left edge).
  if (level != Lod::Far) paintSpreadColumns(ctx);
  // TX.groups: a closed group's miniature of its contents (its boxes and wires in the block's body, under the title).
  const bool medallion = th.style.collapsed == ui::Theme::CollapsedStyle::Medallion;  // TH.3 (read once)
  for (const Node& n : pp.nodes) {
    if (!n.group || n.groupOpen || n.mini.empty() || !mine(n) || n.folded) continue;
    const float foot = n.strip != kNone ? doc::kStripH * n.scale : 0.0f;  // BR22.B
    const Rect r = deviceRect(n.x + 8.0f, n.y + 20.0f, n.w - 16.0f, n.h - 26.0f - foot);
    if (!overlaps(r, clip) || r.x1 - r.x0 < 12.0f || r.y1 - r.y0 < 8.0f) continue;
    if (medallion) {  // TH.3: a medallion tile instead of the miniature
      paintMedallion(dl, r, s, th.circuit.subcircuitFill, th.circuit.symbolFill, th.face.value);
      continue;
    }
    // The miniature keeps its aspect, centred in the body.
    float mx0 = 1.0f, my0 = 1.0f, mx1 = 0.0f, my1 = 0.0f;
    for (const Node::MiniBox& b : n.mini) mx0 = std::min(mx0, b.x0), my0 = std::min(my0, b.y0), mx1 = std::max(mx1, b.x1), my1 = std::max(my1, b.y1);
    const float k = std::min((r.x1 - r.x0), (r.y1 - r.y0) * 3.0f);
    const float w = k, h = std::min(r.y1 - r.y0, k / 3.0f);
    const float ox = std::round((r.x0 + r.x1 - w) * 0.5f), oy = std::round((r.y0 + r.y1 - h) * 0.5f);
    auto at = [&](float u, float v) { return Vec2{ox + u * w, oy + v * h}; };
    const float lw = std::max(1.0f, std::round(us));
    // CB.1: orthogonal, as the group's cables are opened (the same path function at the miniature's size: a stub of a
    // few px, sharp corners; a wire back to an earlier box runs under the two).
    const ui::Rgba wc = ui::mulAlpha(th.circuit.wireAudio, 0.8f);
    ui::FacePainter fp(dl, ui::FaceTransform{});
    for (size_t i = 0; i + 1 < n.miniWires.size(); i += 2) {
      const Vec2 a = at(n.miniWires[i].x, n.miniWires[i].y), b = at(n.miniWires[i + 1].x, n.miniWires[i + 1].y);
      circuit::OrthoEnds oe;
      oe.a = {a.x, a.y}, oe.b = {b.x, b.y};
      oe.scale = std::max(2.0f * us, 0.04f * w) / circuit::kOrthoStub;
      const circuit::OrthoPath path = circuit::orthoPath(oe, {});
      Vec2 line[circuit::kOrthoMaxPoints];
      for (uint32_t q = 0; q < path.n; ++q) line[q] = {std::round(path.p[q].x) + 0.5f * lw, std::round(path.p[q].y) + 0.5f * lw};
      fp.polyline(std::span<const Vec2>(line, path.n), lw, wc);
    }
    const bool names = ctx.res.uiFonts != nullptr && ctx.res.text != nullptr && level == Lod::Near;
    for (const Node::MiniBox& b : n.mini) {
      const Vec2 a = at(b.x0, b.y0), c = at(b.x1, b.y1);
      const Rect br{a.x, a.y, std::max(a.x + 2.0f, c.x), std::max(a.y + 2.0f, c.y)};
      dl.addRectFilled(br, b.terminal ? ui::mulAlpha(th.circuit.wireAudio, 0.5f) : th.circuit.symbolFill);
      dl.addRectStroke(br, ui::mulAlpha(th.circuit.symbolStroke, 0.8f), lw);
      // TMM.13-fix2 (MM review M9): a closed group read as two empty boxes — each member's name in its box (truncated;
      // left out where even a few letters do not fit).
      if (names && !b.terminal && !b.name.empty()) {
        const ui::FontId font = ctx.res.uiFonts->small;
        const auto px = static_cast<int32_t>(ctx.res.text->metrics(font).pixelSize);
        const auto bw = static_cast<int32_t>(br.x1 - br.x0) - static_cast<int32_t>(std::round(6.0f * us));
        if (bw >= 3 * px / 2 && br.y1 - br.y0 >= static_cast<float>(px) + 2.0f) {
          const ui::TextRun run = ctx.res.text->shapeTruncated(font, b.name, bw);
          ui::TextSystem::drawRun(dl, run,
                                  {std::round((br.x0 + br.x1 - static_cast<float>(run.advance)) * 0.5f),
                                   static_cast<float>(paint::capCentredBaseline(static_cast<int32_t>(br.y0), static_cast<int32_t>(br.y1 - br.y0),
                                                                                static_cast<uint32_t>(px)))},
                                  th.circuit.symbolText);
        }
      }
    }
  }
  (void)ps;
  const bool text = ctx.res.uiFonts != nullptr && ctx.res.text != nullptr && level == Lod::Near;
  paintFocus(ctx, *this, view_);
  if (level != Lod::Far) {
    for (uint32_t i = 0; i < pp.nodes.size(); ++i) {
      const Node& n = pp.nodes[i];
      if (i < ps.sceneNode.size() && ps.sceneNode[i] == kNone) continue;  // expanded: its atoms are drawn
      if (!mine(n)) continue;
      const Rect nr = deviceRect(n.x, n.y, n.w, n.h);
      if (!overlaps(nr, clip)) continue;
      const Band& band = pp.bands[n.band];
      if (!shownNode(n)) {
        continue;  // TL.1: a lane (paintUnderlay), a folded band's block
      } else if (n.kind == NodeKind::Device && ((!n.lowered && !n.noteStage) || !n.active || !band.active || n.frozen)) {
        // Bypassed (deactivated, missing, on a deactivated track, a render in its place): veiled; the chain wire passes under it.
        const Rect r = snapRect(nr);
        if (n.mathOp) {  // MX.18: a round one-operation face — its circle veiled; the dim glyph and the unlit button say it
          // (MX.24: the circle under the label strip — the panel's round shape, not the block's rect)
          const Rect cr = n.panelRound ? deviceRect(n.x + (n.roundX - n.roundR) * n.scale, n.y + (n.roundY - n.roundR) * n.scale,
                                                     2.0f * n.roundR * n.scale, 2.0f * n.roundR * n.scale)
                                       : nr;
          dl.addCircleFilled({(cr.x0 + cr.x1) * 0.5f, (cr.y0 + cr.y1) * 0.5f}, (cr.y1 - cr.y0) * 0.5f, ui::mulAlpha(th.circuit.background, 0.55f));
          continue;
        }
        dl.addRectFilled(r, ui::mulAlpha(th.circuit.background, 0.55f));
        if (text) {
          const char* why = n.missing ? "missing" : !n.active ? "off" : n.frozen ? "frozen" : "inactive";
          const ui::IRect box{static_cast<int32_t>(r.x0), static_cast<int32_t>(r.y1 - std::round(14.0f * s)), static_cast<int32_t>(r.x1 - r.x0),
                              static_cast<int32_t>(std::round(12.0f * s))};
          // On a plate, so that it reads over what the block has there.
          const ui::TextRun run = ctx.res.text->shapeTruncated(ctx.res.uiFonts->small, why, box.w);
          const auto pad = std::max(1, static_cast<int32_t>(std::lround(4.0f * us)));
          const auto high = std::max(box.h, static_cast<int32_t>(ctx.res.text->metrics(ctx.res.uiFonts->small).pixelSize) + 2 * static_cast<int32_t>(std::lround(us)));
          const ui::IRect plate{box.x + (box.w - run.advance) / 2 - pad, box.y + (box.h - high) / 2, run.advance + 2 * pad, high};
          if (run.advance > 0) dl.addRectFilled(ui::intersect(plate, toIRect(r)).toRect(), ui::mulAlpha(th.circuit.background, 0.85f));
          paint::text(ctx, ctx.res.uiFonts->small, box, why, th.circuit.pinText, ui::TextAlign::Center);
        }
      }
    }
    paintChains(ctx);  // SV.2: the silent chains' veils, their M and S (chain_buttons.cpp)
    // BP.1: every module's Bypass button, over its face and over its veil (full strength while bypassed): the device
    // chain activator's square, lit while the module is on.
    for (uint32_t i = 0; i < pp.nodes.size(); ++i) {
      const Node& n = pp.nodes[i];
      if (!n.bypassable || !mine(n)) continue;
      if (i < ps.sceneNode.size() && ps.sceneNode[i] == kNone && !(n.group && n.groupOpen)) continue;  // drawn as its atoms
      LaneRect b;
      if (!bypassShown(i, b)) continue;
      if (n.group && n.groupOpen) {  // TX.drag-grow: at the grown frame's top-right, as the panel button
        const WorldRect fr = frameNow(i);
        const float ox = fr.x1 - (n.x + n.w), oy = fr.y0 - n.y;
        b = {b.x0 + ox, b.y0 + oy, b.x1 + ox, b.y1 + oy};
      }
      const Rect r = snapRect(deviceRect(b.x0, b.y0, b.x1 - b.x0, b.y1 - b.y0));
      if (!overlaps(r, clip)) continue;
      const float side = std::max(4.0f, std::round((r.x1 - r.x0) * (10.0f / 16.0f)));
      const ui::IRect sq{static_cast<int32_t>(std::round((r.x0 + r.x1 - side) * 0.5f)), static_cast<int32_t>(std::round((r.y0 + r.y1 - side) * 0.5f)),
                         static_cast<int32_t>(side), static_cast<int32_t>(side)};
      paint::box(dl, sq, ctx.scale.exact(1.0f), n.active ? th.device.activatorOn : th.device.activatorOff, th.device.border);
    }
  }
  if (level != Lod::Near) {
    // M4 review L13: every block labelled below the near level (the canvas writes titles in the blocks from Near): its
    // name in a pill over the top of the block, as wide as the name (never cut), centred; a pill that would overlap
    // one already placed is left out (bands first in lane order, so the earlier block keeps its label).
    if (ctx.res.uiFonts != nullptr && ctx.res.text != nullptr) {
      ui::TextSystem& ts = *ctx.res.text;
      const ui::FontId font = ctx.res.uiFonts->small;
      const auto px = static_cast<float>(ts.metrics(font).pixelSize);
      const float pad = std::round(3.0f * us), lh = std::round(px + 4.0f * us);
      std::vector<Rect> placed;
      // TMM.13-fix2 (MM review "UI and aesthetic" 3): the bands' own titles first, so a block's pill never covers one (the
      // lane windows' "Notes" sat on "Keys", "Pad", "Mod"): it moves into its block's top, or is left out.
      for (const Band& b : pp.bands) {
        if (pp.scoped) break;
        if ((bandLifted(static_cast<uint32_t>(&b - pp.bands.data())) ? 1 : 0) != layer) continue;
        const WorldRect bw = bandNow(static_cast<uint32_t>(&b - pp.bands.data()));
        const Rect br = snapRect(deviceRect(bw.x0, bw.y0, bw.x1 - bw.x0, bw.y1 - bw.y0));
        if (!overlaps(br, clip) || br.y1 - br.y0 < px + 2.0f) continue;
        if (b.folded && b.headX1 > b.headX0) continue;  // CI.1: its header has the name
        const float bar = std::max(2.0f, std::round(3.0f * us));
        const ui::TextRun run = ts.shape(font, b.name);
        const float stripH = metrics::kTitle * deviceScale();
        if (stripH >= px + 2.0f) {  // the strip holds the name (paintUnderlay): keep pills off it
          placed.push_back({br.x0, br.y0, br.x0 + bar + 6.0f + static_cast<float>(run.advance) + 4.0f * us, br.y0 + stripH});
          continue;
        }
        // The band's name as a pill at its top-left corner, over its blocks (they would hide text under them).
        const Rect box{br.x0 + bar + 1.0f, br.y0 + 1.0f, br.x0 + bar + 1.0f + static_cast<float>(run.advance) + 2.0f * pad, br.y0 + 1.0f + lh};
        placed.push_back(box);
        dl.addRoundedRectFilled(box, 2.0f * us, ui::withAlpha(th.surface.sunken, 235));
        // (SW.U2: the chrome's text on the chrome's sunken pill: Cream Board's pill is light)
        ui::TextSystem::drawRun(dl, run, {box.x0 + pad, static_cast<float>(paint::capCentredBaseline(static_cast<int32_t>(box.y0), static_cast<int32_t>(lh), static_cast<uint32_t>(px)))},
                                th.text.primary);
        // SW.U3 (trim Hazard, as paintUnderlay's in the strip): the band header's hazard block after the pill.
        if (th.style.trim == ui::Theme::TrimStyle::Hazard) {
          const float x0 = box.x1 + std::round(4.0f * us), w = std::round(std::max(28.0f * us, 56.0f * deviceScale()));
          if (x0 + w <= br.x1 - 4.0f * us) {
            const Rect hz = snapRect({x0, box.y0 + 1.0f, x0 + w, box.y1 - 1.0f});
            paintHazard(dl, hz, std::max(2.0f, std::round(3.0f * us)), th.accent.primary, ui::withAlpha(th.surface.sunken, 235));
            placed.push_back(hz);
          }
        }
      }
      for (uint32_t i = 0; i < pp.nodes.size(); ++i) {
        const Node& n = pp.nodes[i];
        if (i < ps.sceneNode.size() && ps.sceneNode[i] == kNone) continue;  // opened: its frame has the title
        if (!mine(n) || !shownNode(n)) continue;
        if (n.kind == NodeKind::Sum || n.kind == NodeKind::Output || n.kind == NodeKind::Terminal || n.kind == NodeKind::Input ||
            n.kind == NodeKind::AudioIn) continue;  // the symbol says it
        // TMM.4: a face is label-free; TX.panel-faces: a panel has its title; TX.mixer-look: so has a mixer's face.
        if (n.face != nullptr || n.groupPanel || n.kind == NodeKind::Mixer) continue;  // GU.3: a group's panel
        if (n.editor || n.pluginFace) continue;  // VP.6 / PB.4: a plugin's editor or plugin face has its title strip
        if (n.symbol) continue;  // GU.5b: an atom block's symbol says what it is
        const Rect nr = deviceRect(n.x, n.y, n.w, n.h);
        if (nr.x1 - nr.x0 < 24.0f * us || !overlaps(nr, clip)) continue;
        const ui::TextRun run = ts.shape(font, n.title);
        const float w = static_cast<float>(run.advance) + 2.0f * pad;
        const float cx = std::round((nr.x0 + nr.x1) * 0.5f);
        // Inside the block's top where it is tall enough, else just above it.
        const float y0 = nr.y1 - nr.y0 >= lh + 2.0f ? std::round(nr.y0 + 1.0f) : std::round(nr.y0 - lh - 1.0f);
        Rect box{std::round(cx - w * 0.5f), y0, std::round(cx - w * 0.5f) + w, y0 + lh};
        auto isFree = [&](const Rect& b) {
          bool f = true;
          for (const Rect& q : placed) f = f && (b.x1 <= q.x0 || q.x1 <= b.x0 || b.y1 <= q.y0 || q.y1 <= b.y0);
          return f;
        };
        if (!isFree(box)) {  // over a band's title (or another pill): into the block's top instead
          box.y0 = std::round(nr.y0 + 1.0f);
          box.y1 = box.y0 + lh;
          if (!isFree(box)) continue;
        }
        placed.push_back(box);
        dl.addRoundedRectFilled(box, 2.0f * us, ui::withAlpha(th.surface.sunken, 225));
        ui::TextSystem::drawRun(dl, run, {box.x0 + pad, static_cast<float>(paint::capCentredBaseline(static_cast<int32_t>(box.y0), static_cast<int32_t>(lh), static_cast<uint32_t>(px)))},
                                th.text.primary);  // (SW.U2: as the band pills)
      }
    }
  }
  {
    // z⁻¹ on wires with an automatic 1-sample delay (SPEC §15 2026-10-24).
    // TX.cables: on a cable, halfway along it as it hangs now (it rides the swing).
    // SW-A-31: a delayed cable's scene wire from one pass over the wires, made at the first such cable (not one search
    // of every wire per delayed cable per paint).
    std::vector<uint32_t> wireOfEdge;
    if (text && !liftPass)
      for (uint32_t k = 0; k < pp.edges.size(); ++k) {
        const Edge& e = pp.edges[k];
        if (!e.delayed || e.points.size() < 2) continue;
        graph::Point2 a = e.points[e.points.size() / 2 - (e.points.size() % 2 == 0 ? 1 : 0)];
        if (e.cable) {
          if (wireOfEdge.empty()) {
            wireOfEdge.assign(pp.edges.size(), kNone);
            for (uint32_t w = static_cast<uint32_t>(ps.modelEdge.size()); w-- > 0;)  // (the first wire of an edge, as the search found)
              if (ps.modelEdge[w] < wireOfEdge.size()) wireOfEdge[ps.modelEdge[w]] = w;
          }
          if (wireOfEdge[k] != kNone) a = cableMidpoint(wireOfEdge[k]);
        }
        const Vec2 c = toDevice(a);
        const ui::IRect box{static_cast<int32_t>(c.x) - static_cast<int32_t>(14.0f * us), static_cast<int32_t>(c.y) - static_cast<int32_t>(7.0f * us),
                            static_cast<int32_t>(28.0f * us), static_cast<int32_t>(14.0f * us)};
        if (!overlaps(box.toRect(), clip)) continue;
        paint::box(dl, box, 3.0f * us, th.circuit.costBg, th.circuit.cost);
        paint::text(ctx, ctx.res.uiFonts->small, box, "z\xE2\x81\xBB\xC2\xB9", th.circuit.cost, ui::TextAlign::Center);
      }
    // BR17.G: a latency tag on each cable leaving a block that reports latency (Node::latencyMs: a lookahead, a Linear
    // Imager EQ; a group, the largest inside it) — "3.0 ms", a quarter of the way along it from its source, where it is
    // added. Not on a loop's 1-sample delay (its z⁻¹ tag above), nor where nothing reports any.
    if (text && !liftPass)
      for (uint32_t k = 0; k < pp.edges.size(); ++k) {
        const Edge& e = pp.edges[k];
        if (e.from >= pp.nodes.size() || e.points.size() < 2) continue;
        const Node& src = pp.nodes[e.from];
        if (!(src.latencyMs > 0.0f) || !mine(src) || !shownNode(src)) continue;
        const graph::Point2 p0 = e.points[0], p1 = e.points[1];
        const Vec2 c = toDevice({p0.x + (p1.x - p0.x) * 0.25f, p0.y + (p1.y - p0.y) * 0.25f});
        char label[24];
        std::snprintf(label, sizeof label, src.latencyMs < 10.0f ? "%.1f ms" : "%.0f ms", static_cast<double>(src.latencyMs));
        const ui::IRect box{static_cast<int32_t>(c.x) - static_cast<int32_t>(20.0f * us), static_cast<int32_t>(c.y) - static_cast<int32_t>(7.0f * us),
                            static_cast<int32_t>(40.0f * us), static_cast<int32_t>(14.0f * us)};
        if (!overlaps(box.toRect(), clip)) continue;
        paint::box(dl, box, 3.0f * us, th.circuit.costBg, th.circuit.cost);
        paint::text(ctx, ctx.res.uiFonts->small, box, label, th.circuit.cost, ui::TextAlign::Center);
      }
    // BR.K: a tiny "!" beside a group's port where audio stops (Port::deadEnd, from the model): above the pin, on the
    // side its cables would leave (inputs left of it, outputs right). BR20.A: the same beside an input that a cable from
    // an instrument's In reaches but that reads no note signal (Port::notesRefused). BR21.D: the boxes from warnMarks
    // (the hover's too).
    if (text) {
      warnMarks(warnScratch_, us);
      for (const WarnMark& m : warnScratch_) {
        if (m.kind == WarnMark::Kind::Refused || !mine(pp.nodes[m.node]) || !overlaps(m.box.toRect(), clip)) continue;
        paint::box(dl, m.box, 2.0f * us, th.circuit.costBg, th.code.warning);
        paint::text(ctx, ctx.res.uiFonts->small, m.box, "!", th.code.warning, ui::TextAlign::Center);
      }
    }
  }
  // FD.9: a "!" tag in the error colour at every input a cut cable ends on (Port::refused), from the middle level up:
  // the refusal shows on the module itself, closed or open.
  if (level != Lod::Far && !liftPass && ctx.res.uiFonts != nullptr && ctx.res.text != nullptr && view_.context().anyWireErrors()) {
    warnMarks(warnScratch_, us);
    for (const WarnMark& m : warnScratch_) {
      if (m.kind != WarnMark::Kind::Refused || !mine(pp.nodes[m.node]) || !overlaps(m.box.toRect(), clip)) continue;
      paint::box(dl, m.box, 3.0f * us, th.code.error, th.code.error);
      paint::text(ctx, ctx.res.uiFonts->small, m.box, "!", th.circuit.background, ui::TextAlign::Center);
    }
  }

  // CPU cost labels (Show CPU Cost): ns per sample above each device block's right end.
  if (view_.showCosts() && level != Lod::Far && ctx.res.uiFonts != nullptr && ctx.res.text != nullptr) {
    ui::TextSystem& ts = *ctx.res.text;
    const ui::FontId font = ctx.res.uiFonts->small;
    const int32_t lh = static_cast<int32_t>(std::round(14.0f * us)), pad = static_cast<int32_t>(std::round(4.0f * us));
    for (uint32_t i = 0; i < pp.nodes.size(); ++i) {
      const float ns = view_.deviceCost(i);
      if (ns < 0.0f || pp.nodes[i].kind != NodeKind::Device || !mine(pp.nodes[i])) continue;
      const Node& n = pp.nodes[i];
      const Vec2 tr = toDevice({n.x + n.w, n.y});
      const std::string label = circuit::formatCostNs(static_cast<double>(ns));
      const int32_t w = ts.shape(font, label).advance + 2 * pad;
      const ui::IRect box{static_cast<int32_t>(tr.x) - w, static_cast<int32_t>(tr.y) - lh - 1, w, lh};
      if (!overlaps(box.toRect(), clip)) continue;
      paint::box(dl, box, 3.0f * us, th.circuit.costBg, 0);
      paint::text(ctx, font, box, label, th.circuit.cost, ui::TextAlign::Center);
    }
  }
}

// ---- FD.5 / FD.10 / FD.11: the lane tabs (project_patch_view.h "LANE TABS") -------------------------------------------

namespace {
// FD.13 (user 2026-12-05: "the buttons should stay a fixed reasonable size relative to the size of the module"): every
// size of the strip — the tab cell, the page around the block, the cards behind it, the Spread column — is node-space
// units times the canvas's device scale (zoom × UI scale), as the module's own face is: kLaneTabCell device px at 100 %
// zoom (FD.9's size there), half that at 50 %, twice at 200 %. (Replaces FD.9's "never shrinking on screen" clamp, which
// made the strip shrink against the module as the zoom grew and the page's width jump with it.)
constexpr float kLaneTabCell = 22.0f;   // a tab's cell (node units)
constexpr float kLanePagePad = 5.0f;    // the front page around the block
constexpr float kLaneTabInset = 4.0f;   // the strip's start from the page's left edge
constexpr float kLaneCardStep = 4.0f;   // each card behind: this much further up-right
constexpr uint32_t kLaneCards = 2;      // the card edges behind the front page
constexpr float kLaneTabSink = 3.0f;    // an unselected tab sits this much lower (its foot behind the cards)
constexpr float kAllTabWidth = 1.6f;    // the All tab, in cells
constexpr float kLaneTabRadius = 4.0f;  // a tab's and a page's corners
constexpr float kLaneTabMinCell = 12.0f;  // BR.N: the narrowest tab (node units): a module narrower widens its page
constexpr float kLaneTabMaxWide = 2.0f;   // BR.N: the widest tab, in nominal cells (a wide module's tabs stop growing)
float laneUnit(float deviceScale, float n) noexcept { return std::round(n * deviceScale); }
float laneLine(float deviceScale) noexcept { return std::max(1.0f, std::round(deviceScale)); }

// BR.N (user 2026-12-05: "the multiple tabs ... need to scale WITH the module inside"): the tab row spans the module's
// page — All (kAllTabWidth cells) and the first row of lanes share the page's width between its insets, so the strip
// is as wide as the module at every zoom and lane count, never wider (FD.13's page widened to its tabs: a narrow module
// sat in an empty page). A tab is as tall as the nominal cell (kLaneTabCell); its width runs from
// kLaneTabMinCell (a module narrower than that strip widens its page, as before) to kLaneTabMaxWide nominal cells.
// MD.5: the cell's width is a FRACTION of a pixel wide where the page does not divide evenly — the tabs' edges are each
// rounded to a pixel (laneTabRect), so the row ends exactly at the page's inset: the whole-pixel cell left up to
// units − 1 px (about 9) unused at the right. (Past kLaneTabMaxWide the row stays at the page's left, as tabs do.)
struct LaneTabCell {
  float w = 0.0f, h = 0.0f;
};
LaneTabCell laneTabCell(float deviceScale, float pageWidth, uint32_t lanes) noexcept {
  const float nominal = laneUnit(deviceScale, kLaneTabCell);
  const float units = kAllTabWidth + static_cast<float>(std::clamp<uint32_t>(lanes, 1, ProjectCanvas::kLaneTabsPerRow));
  const float fit = (pageWidth - 2.0f * laneUnit(deviceScale, kLaneTabInset)) / units;
  LaneTabCell c;
  c.w = std::clamp(fit, std::max(1.0f, laneUnit(deviceScale, kLaneTabMinCell)), std::max(1.0f, kLaneTabMaxWide * nominal));
  c.h = nominal;  // (the height stays: a tab's foot sinks behind the cards, whose stack is half a nominal cell)
  return c;
}
float laneStripWidth(float deviceScale, const LaneTabCell& c, uint32_t lanes) noexcept {
  return 2.0f * laneUnit(deviceScale, kLaneTabInset) +
         std::round(c.w * (kAllTabWidth + static_cast<float>(std::min<uint32_t>(lanes, ProjectCanvas::kLaneTabsPerRow))));
}
}  // namespace

// The region a node's lane decorations live in (device px): inside an opened capsule, its frame below its title strip
// (each enclosing one's too) — drawn over the capsule, under its title; at the top level unbounded.
ui::Rect ProjectCanvas::laneClip(uint32_t node) const {
  const ProjectPatch& pp = view_.patch();
  constexpr float kFar = 1e9f;  // (the top level: no bound — the canvas's own clip cuts what is off it)
  Rect out{-kFar, -kFar, kFar, kFar};
  const float s = deviceScale();
  const uint8_t layer = liftLayerOf(node);
  uint32_t depth = 0;
  for (uint32_t c = node < pp.nodes.size() ? pp.nodes[node].capsule : kNone; c != kNone && c < pp.nodes.size() && depth < 16;
       c = pp.nodes[c].capsule, ++depth) {
    if (liftLayerOf(c) != layer) break;  // (a block dragged out of its capsule is drawn on its own)
    const WorldRect f = frameNow(c);
    const Rect r = deviceRect(f.x0, f.y0, f.x1 - f.x0, f.y1 - f.y0);
    out.x0 = std::max(out.x0, r.x0);
    out.x1 = std::min(out.x1, r.x1);
    out.y0 = std::max(out.y0, r.y0 + std::round(metrics::kCapsuleTitle * s));
    out.y1 = std::min(out.y1, r.y1);
  }
  return out;
}

// BR.W (user 2026-12-06: "surrounding container should shrink and grow with it so its a constant size relative to the
// object inside"): the decorations' unit is the block's own — the canvas's device scale times the block's scale (S-drag:
// Node::scale, the scale its face is drawn at) — so the page, cards, tabs and Spread column keep their size against the
// face at every block size, as at 1 (they kept the zoom's only: a scaled-down block sat in a page widened to full-size tabs).
float ProjectCanvas::laneScale(uint32_t node) const {
  const ProjectPatch& pp = view_.patch();
  const float k = node < pp.nodes.size() && pp.nodes[node].scale > 0.0f ? pp.nodes[node].scale : 1.0f;
  return deviceScale() * k;
}

float ProjectCanvas::laneTabCellPx(uint32_t node) const { return laneUnit(laneScale(node), kLaneTabCell); }

bool ProjectCanvas::lanePageRect(uint32_t node, Rect& out) const {
  const ProjectPatch& pp = view_.patch();
  if (node >= pp.nodes.size()) return false;
  const Node& n = pp.nodes[node];
  if (n.maskLanes == 0 || !shownNode(n) || n.folded) return false;
  const float s = laneScale(node);
  const Rect nr = deviceRect(n.x, n.y, n.w, n.h);
  const float pad = laneUnit(s, kLanePagePad);
  out = Rect{std::round(nr.x0) - pad, std::round(nr.y0) - pad, std::round(nr.x1) + pad, std::round(nr.y1) + pad};
  // BR.N: the tabs fit the page (laneTabCell); only a module too narrow for the narrowest tabs widens it to them.
  const LaneTabCell cell = laneTabCell(s, out.x1 - out.x0, n.maskLanes);
  out.x1 = std::max(out.x1, out.x0 + laneStripWidth(s, cell, n.maskLanes));
  return true;
}

bool ProjectCanvas::laneTabRect(uint32_t node, uint32_t lane, Rect& out) const {
  Rect page;
  if (!lanePageRect(node, page)) return false;
  const Node& n = view_.patch().nodes[node];
  if (lane != kAllTab && lane >= n.maskLanes) return false;
  const float s = laneScale(node);
  const LaneTabCell cell = laneTabCell(s, page.x1 - page.x0, n.maskLanes);
  // (MD.5: every edge rounded on its own — the tabs differ by a pixel where the cell is a fraction, and fill the row.)
  const float x0 = page.x0 + laneUnit(s, kLaneTabInset);
  auto edge = [&](float cells) { return x0 + std::round(cell.w * cells); };
  if (lane == kAllTab) {
    out = Rect{x0, page.y0 - cell.h, edge(kAllTabWidth), page.y0};
    return true;
  }
  // Rows of eight on the page's top edge, after the All tab; lanes 9–16 a row above, from lane 1's x.
  const float at = kAllTabWidth + static_cast<float>(lane % kLaneTabsPerRow);
  const float y1 = page.y0 - cell.h * static_cast<float>(lane / kLaneTabsPerRow);
  out = Rect{edge(at), y1 - cell.h, edge(at + 1.0f), y1};
  return true;
}

// FD.13: what of a tab is drawn (paintLaneTabs), so what a press hits: a tab that sits back shows from its sunk top to
// where the cards (the first row) or the row under it (the row above) cover its foot; the selected one down to the page
// it joins (in the row above: its cell). Inside an opened capsule, only within the capsule under its title strip.
bool ProjectCanvas::laneTabShownRect(uint32_t node, uint32_t lane, Rect& out) const {
  Rect cell, page;
  if (!laneTabRect(node, lane, cell) || !lanePageRect(node, page)) return false;
  const Node& n = view_.patch().nodes[node];
  const std::optional<ViewContext::LaneTab> tab = view_.context().laneTab();
  const uint32_t selected = tab && tab->module == n.device ? tab->lane : kAllTab;
  const float s = laneScale(node), lw = laneLine(s), sink = laneUnit(s, kLaneTabSink), step = laneUnit(s, kLaneCardStep);
  const bool firstRow = lane == kAllTab || lane < kLaneTabsPerRow;
  out = Rect{cell.x0 + lw, cell.y0, cell.x1 - lw, cell.y1};
  if (lane == selected) {
    if (firstRow) out.y1 = page.y0;
  } else {
    out.y0 += sink;
    out.y1 = firstRow ? page.y0 - step * static_cast<float>(kLaneCards) : cell.y1 + sink;
  }
  const Rect c = laneClip(node);
  out = Rect{std::max(out.x0, c.x0), std::max(out.y0, c.y0), std::min(out.x1, c.x1), std::min(out.y1, c.y1)};
  return out.x1 > out.x0 && out.y1 > out.y0;
}

// FD.13: whether module `node`'s lane decorations (its stack, its tabs, its Spread column) are what is drawn at `d`:
// no pin there and no other block — a lane strip and an opened capsule the module sits in are drawn under them (the
// capsule's title strip is kept out by laneClip).
bool ProjectCanvas::laneDecorationFree(uint32_t node, Vec2 d) const {
  const ProjectPatch& pp = view_.patch();
  if (pinAt(d).valid()) return false;
  const uint32_t over = nodeAt(d);
  if (over == kNone || pp.nodes[over].kind == NodeKind::Lane) return true;
  uint32_t depth = 0;
  for (uint32_t c = pp.nodes[node].capsule; c != kNone && c < pp.nodes.size() && depth < 16; c = pp.nodes[c].capsule, ++depth)
    if (c == over) return true;
  return false;
}

ProjectCanvas::LaneTabHit ProjectCanvas::laneTabAt(Vec2 d) const {
  const ProjectPatch& pp = view_.patch();
  if (!scene() || lod() == Lod::Far) return {};
  auto in = [&](const Rect& r) { return d.x >= r.x0 && d.x < r.x1 && d.y >= r.y0 && d.y < r.y1; };
  for (uint32_t i = static_cast<uint32_t>(pp.nodes.size()); i-- > 0;) {
    const Node& n = pp.nodes[i];
    if (n.maskLanes == 0) continue;
    Rect r;
    LaneTabHit hit;
    if (laneTabShownRect(i, kAllTab, r) && in(r)) hit = {i, kAllTab};
    for (uint32_t lane = 0; lane < n.maskLanes && !hit.valid(); ++lane)
      if (laneTabShownRect(i, lane, r) && in(r)) hit = {i, lane};
    if (!hit.valid()) continue;
    // SW-A-06: the tabs are drawn under the blocks and their pins: what is drawn over them takes the press.
    return laneDecorationFree(i, d) ? hit : LaneTabHit{};
  }
  return {};
}

// FD.13: the page stack (the front page and the cards behind it) is drawn as the module's own plate: a press on it (not
// on a tab, not on what is drawn over it) is a press on the module.
uint32_t ProjectCanvas::lanePageAt(Vec2 d) const {
  const ProjectPatch& pp = view_.patch();
  if (!scene() || lod() == Lod::Far) return kNone;
  for (uint32_t i = static_cast<uint32_t>(pp.nodes.size()); i-- > 0;) {
    if (pp.nodes[i].maskLanes == 0) continue;
    const float cardStep = laneUnit(laneScale(i), kLaneCardStep), stack = cardStep * static_cast<float>(kLaneCards);
    Rect page;
    if (!lanePageRect(i, page)) continue;
    const Rect c = laneClip(i);
    const Rect st{std::max(page.x0, c.x0), std::max(page.y0 - stack, c.y0), std::min(page.x1 + stack, c.x1), std::min(page.y1, c.y1)};
    if (!(d.x >= st.x0 && d.x < st.x1 && d.y >= st.y0 && d.y < st.y1)) continue;
    // (the stack's outline: no card up-left of the first card's edge, nothing right of the page under the cards)
    if (d.y < page.y0 && d.x < page.x0 + cardStep) continue;
    if (d.x >= page.x1 && d.y >= page.y1 - stack) continue;
    if (nodeAt(d) == i) return kNone;  // the block itself
    return laneDecorationFree(i, d) ? i : kNone;
  }
  return kNone;
}

void ProjectCanvas::startPageFlip() {
  const std::optional<ViewContext::LaneTab> tab = view_.context().laneTab();
  if (tab == flipSeen_) return;
  // The page that flips in: the module whose lane is shown now, else (back to All) the one that showed one.
  flip_ = tab ? tab->module : flipSeen_ ? flipSeen_->module : doc::DeviceId{};
  flipSeen_ = tab;
  flipT0_ = -1.0;
  flipP_ = 0.0f;
  markDirty();
  if (flip_.valid()) requestFrame();
}

// FD.13: the stacks of the modules directly in opened capsule `capsule` (kNone: at the top level), each clipped to the
// capsule under its title strip (laneClip): drawn after the capsule (over its body), before the blocks.
void ProjectCanvas::paintLaneTabs(ui::PaintContext& ctx, uint32_t capsule) {
  const ui::Theme& th = *ctx.res.theme;
  const ProjectPatch& pp = view_.patch();
  const ui::IRect clip = ui::intersect(ctx.clip, rect());
  const uint8_t layer = paintLayer();
  const Rgba page = ui::lerp(th.surface.panel, th.surface.raised, 0.3f);
  const Rgba edge = ui::lerp(th.surface.raised, th.circuit.symbolText, 0.25f);
  const Rgba back = ui::lerp(page, th.circuit.background, 0.55f);  // a tab that sits back
  const std::optional<ViewContext::LaneTab> tab = view_.context().laneTab();
  const bool fonts = ctx.res.uiFonts != nullptr && ctx.res.text != nullptr;
  for (uint32_t i = 0; i < pp.nodes.size(); ++i) {
    const Node& n = pp.nodes[i];
    if (n.maskLanes == 0 || liftLayerOf(i) != layer) continue;
    const uint32_t in = n.capsule != kNone && n.capsule < pp.nodes.size() && liftLayerOf(n.capsule) == layer ? n.capsule : kNone;
    if (in != capsule) continue;
    const float s = laneScale(i);  // BR.W: the block's own unit
    const float lw = laneLine(s);
    const float step = laneUnit(s, kLaneCardStep), sink = laneUnit(s, kLaneTabSink);
    const float radius = laneUnit(s, kLaneTabRadius);
    Rect front, all;
    if (!lanePageRect(i, front) || !laneTabRect(i, kAllTab, all)) continue;
    const uint32_t rows = (n.maskLanes + kLaneTabsPerRow - 1) / kLaneTabsPerRow;
    const float cell = all.y1 - all.y0;
    const Rect whole{front.x0 - 2.0f * step, front.y0 - cell * static_cast<float>(rows) - 2.0f * step,
                     front.x1 + static_cast<float>(kLaneCards + 4) * step, front.y1 + 4.0f * step};
    if (!overlaps(whole, clip)) continue;
    const bool clipped = capsule != kNone;
    if (clipped) ctx.dl.pushClip(laneClip(i));
    const uint32_t selected = tab && tab->module == n.device ? tab->lane : kAllTab;
    // A tab: its rounded top from `top` (its foot runs on under the page or the cards that cover it).
    auto tabShape = [&](const Rect& r, float top, Rgba fill, Rgba stroke) {
      const Rect t{r.x0 + lw, top, r.x1 - lw, r.y1 + radius};
      ctx.dl.addRoundedRectFilled(t, radius, fill);
      ctx.dl.addRoundedRectStroke(t, radius, stroke, lw);
    };
    // What a tab shows: All its label (a stack glyph without fonts, or where the label would not fit); a lane its dot —
    // filled in the cable's colour while processed, a dim ring while off — and a pip while it has its own values.
    auto tabMark = [&](const Rect& r, float top, uint32_t lane, bool onFront) {
      const Rect body{r.x0, top, r.x1, r.y1};
      if (lane == kAllTab) {
        const Rgba ink = onFront ? th.circuit.symbolText : th.circuit.pinText;
        const bool label = fonts && static_cast<float>(ctx.res.text->metrics(ctx.res.uiFonts->small).pixelSize) <= body.y1 - body.y0;
        if (label) {
          const ui::IRect box{static_cast<int32_t>(body.x0), static_cast<int32_t>(body.y0),
                              static_cast<int32_t>(body.x1 - body.x0), static_cast<int32_t>(body.y1 - body.y0)};
          paint::text(ctx, ctx.res.uiFonts->small, box, "All", ink, ui::TextAlign::Center);
        } else {
          const float cx = (body.x0 + body.x1) * 0.5f, cy = (body.y0 + body.y1) * 0.5f, hw = (body.y1 - body.y0) * 0.25f;
          for (int k = -1; k <= 1; ++k) ctx.dl.addHLine(cx - hw, cx + hw, cy + static_cast<float>(k) * hw * 0.6f, ink, lw);
        }
        return;
      }
      const bool on = (n.lanesOff >> lane & 1u) == 0;
      const float side = std::min(body.x1 - body.x0, body.y1 - body.y0);
      const float r0 = std::max(1.5f, std::round(side * 0.24f));
      const Vec2 c{(body.x0 + body.x1) * 0.5f, (body.y0 + body.y1) * 0.5f};
      if (on) ctx.dl.addCircleFilled(c, r0, onFront ? th.circuit.wireAudio : ui::mulAlpha(th.circuit.wireAudio, 0.75f));
      else ctx.dl.addCircleStroke(c, r0, ui::mulAlpha(th.circuit.wireAudio, 0.45f), lw);
      if ((n.laneOffsets >> lane & 1u) != 0) {
        const float pr = std::max(1.0f, std::round(r0 * 0.45f));
        ctx.dl.addCircleFilled(c, pr, on ? th.surface.sunken : th.circuit.wireAudio);
      }
    };
    // 1. The tabs that sit back (lower, darker; a lane that is off dimmer still), behind the cards; the top row first,
    // so each row's tabs cover the feet of the row above it (what laneTabShownRect hits).
    for (uint32_t row = rows; row-- > 0;)
      for (uint32_t lane = row * kLaneTabsPerRow; lane < std::min<uint32_t>(n.maskLanes, (row + 1) * kLaneTabsPerRow); ++lane) {
        if (lane == selected) continue;
        Rect r;
        if (!laneTabRect(i, lane, r)) continue;
        const bool off = (n.lanesOff >> lane & 1u) != 0;
        tabShape(r, r.y0 + sink, off ? ui::lerp(back, th.circuit.background, 0.5f) : back, ui::mulAlpha(edge, off ? 0.4f : 0.7f));
        tabMark(r, r.y0 + sink, lane, false);
      }
    if (selected != kAllTab) {
      tabShape(all, all.y0 + sink, back, ui::mulAlpha(edge, 0.7f));
      tabMark(all, all.y0 + sink, kAllTab, false);
    }
    // 2. The cards behind the front page, farthest first: up-right, darker, each with a soft shadow.
    for (uint32_t k = kLaneCards; k >= 1; --k) {
      const float o = step * static_cast<float>(k);
      const Rect c{front.x0 + o, front.y0 - o, front.x1 + o, front.y1 - o};
      ctx.dl.addRoundedRectFilled({c.x0 - lw, c.y0 + lw, c.x1 + 2.0f * lw, c.y1 + 3.0f * lw}, radius + 2.0f * lw, ui::rgba(0, 0, 0, 40));
      ctx.dl.addRoundedRectFilled(c, radius, ui::lerp(page, th.circuit.background, 0.2f + 0.2f * static_cast<float>(k)));
      ctx.dl.addRoundedRectStroke(c, radius, ui::mulAlpha(edge, 0.75f - 0.15f * static_cast<float>(k)), lw);
    }
    // 3. The front page; on a flip (startPageFlip) it slides in from the card behind and fades up.
    const float p = flip_ == n.device && flipT0_ >= 0.0 ? flipP_ : 1.0f;
    const float ease = 1.0f - (1.0f - p) * (1.0f - p);
    const float slide = std::round(step * (1.0f - ease));
    const Rect f{front.x0 + slide, front.y0 - slide, front.x1 + slide, front.y1 - slide};
    const float alpha = 0.55f + 0.45f * ease;
    ctx.dl.addRoundedRectFilled({f.x0 - lw, f.y0 + lw, f.x1 + 2.0f * lw, f.y1 + 4.0f * lw}, radius + 2.0f * lw, ui::rgba(0, 0, 0, 60));
    ctx.dl.addRoundedRectFilled(f, radius, ui::mulAlpha(page, alpha));
    // (FD.9: a module with a lane off shows its page's edge in the cable's colour, recognisable before the tabs are.)
    ctx.dl.addRoundedRectStroke(f, radius, n.lanesOff != 0 ? ui::mulAlpha(th.circuit.wireAudio, 0.8f) : edge, lw);
    // 4. The selected tab, joined to the page: its fill, no edge between them.
    Rect sr;
    if (laneTabRect(i, selected, sr)) {
      const Rect sl{sr.x0 + slide, sr.y0 - slide, sr.x1 + slide, sr.y1 - slide};
      if (selected == kAllTab || selected < kLaneTabsPerRow) {
        const Rect t{sl.x0 + lw, sl.y0, sl.x1 - lw, f.y0 + radius};
        ctx.dl.addRoundedRectFilled(t, radius, ui::mulAlpha(page, alpha));
        ctx.dl.addRoundedRectStroke(t, radius, edge, lw);
        ctx.dl.addRectFilled({t.x0 + lw, f.y0 - lw, t.x1 - lw, f.y0 + radius + lw}, ui::mulAlpha(page, alpha));  // the join
      } else {  // a lane in the row above: lit in the page's fill where it is (it would cover a tab of the first row)
        const Rect t{sl.x0 + lw, sl.y0, sl.x1 - lw, sl.y1};
        ctx.dl.addRoundedRectFilled(t, radius, ui::mulAlpha(page, alpha));
        ctx.dl.addRoundedRectStroke(t, radius, th.text.primary, lw);
      }
      tabMark(sl, sl.y0, selected, true);
    }
    if (clipped) ctx.dl.popClip();
  }
}

// FD.10 / FD.11 (user 2026-11-28 / 29): a click on a lane tab shows that lane's page, on All the master page; a
// double-click on a lane tab switches the lane on / off (its first click's selection undone); a right-click opens the
// tab's menu (Reset Lane, Copy Lane to All, Reset All Lanes; All: Reset All Lanes).
bool ProjectCanvas::laneTabPointer(const ui::PointerEvent& e) {
  ProjectPatchView& v = view_;
  // (SW-A-07: in a group panel and the free rack too: their tabs are drawn there.)
  if (e.type != ui::PointerType::Down || drag_ != Drag::None || (e.mods & ui::mod::kAlt)) return false;
  if (e.button != ui::PointerButton::Left && e.button != ui::PointerButton::Right) return false;
  const LaneTabHit h = laneTabAt(e.pos);
  if (!h.valid()) return false;
  if (tree()) tree()->setFocus(this);
  const Node& n = v.patch().nodes[h.node];
  const doc::DeviceId device = n.device;
  ViewContext& ctx = v.context();
  swallowUp_ = true;
  if (e.button == ui::PointerButton::Right) {
    (void)v.openLaneTabMenu(device, h.lane, e.pos);
    return true;
  }
  if (h.lane == kAllTab) {  // the master page (a double-click: the same)
    ctx.setLaneTab(std::nullopt);
    markDirty();
    return true;
  }
  if (e.clickCount >= 2) {  // on / off (FD.5's mask: one undo step); the selection as before the double-click
    if (tabPress_.device == device && tabPress_.lane == h.lane) ctx.setLaneTab(tabPress_.before);
    (void)v.setLaneMask(device, n.lanesOff ^ (uint32_t{1} << h.lane));
    markDirty();
    return true;
  }
  tabPress_ = {device, h.lane, ctx.laneTab()};
  ctx.setLaneTab(ViewContext::LaneTab{device, h.lane});
  markDirty();
  return true;
}

// ---- FD.12: the spread column (project_patch_view.h "SPREAD COLUMN") -------------------------------------------------

bool ProjectCanvas::spreadButtonRect(uint32_t node, SpreadButton button, Rect& out) const {
  return spreadColumnShown(node) && spreadCellRect(node, button, out) && spreadCellFree(node, out);
}

// FD.13: a cell is drawn (and hit) only where it covers no other block (a module body always wins over decorations) and
// lies inside its module's region (laneClip: within an opened capsule, under its title strip).
bool ProjectCanvas::spreadCellFree(uint32_t node, const Rect& cell) const {
  const ProjectPatch& pp = view_.patch();
  const Rect c = laneClip(node);
  if (cell.x0 < c.x0 || cell.y0 < c.y0 || cell.x1 > c.x1 || cell.y1 > c.y1) return false;
  for (uint32_t j = 0; j < pp.nodes.size(); ++j) {
    const Node& o = pp.nodes[j];
    if (j == node || !shownNode(o) || o.folded || o.kind == NodeKind::Lane || o.kind == NodeKind::Terminal || o.kind == NodeKind::Input ||
        o.kind == NodeKind::AudioIn)
      continue;
    bool around = false;  // an opened capsule the module sits in (its body is under the column)
    uint32_t depth = 0;
    for (uint32_t k = pp.nodes[node].capsule; k != kNone && k < pp.nodes.size() && depth < 16 && !around; k = pp.nodes[k].capsule, ++depth)
      around = k == j;
    if (around) continue;
    const Rect r = deviceRect(o.x, o.y, o.w, o.h);
    if (r.x0 < cell.x1 && cell.x0 < r.x1 && r.y0 < cell.y1 && cell.y0 < r.y1) return false;
  }
  return true;
}

bool ProjectCanvas::spreadColumnShown(uint32_t node) const {
  const ProjectPatch& pp = view_.patch();
  if (node >= pp.nodes.size() || pp.nodes[node].maskLanes == 0) return false;
  const doc::DeviceId module = pp.nodes[node].device;
  if (columnHover_.valid() && columnHover_ == module) return true;
  const ViewContext& ctx = view_.context();
  if (const std::optional<ViewContext::LaneSpreadTool> t = ctx.laneSpreadTool(); t && t->on && t->module == module) return true;
  if (const std::optional<ViewContext::LaneTab> t = ctx.laneTab(); t && t->module == module) return true;
  const std::vector<uint32_t>& sn = view_.scene().sceneNode;
  return node < sn.size() && sn[node] != kNone && nodeSelected(sn[node]);
}

void ProjectCanvas::hoverSpreadColumn(Vec2 pos) {
  const ProjectPatch& pp = view_.patch();
  auto in = [&](const Rect& r) { return pos.x >= r.x0 && pos.x < r.x1 && pos.y >= r.y0 && pos.y < r.y1; };
  doc::DeviceId now;
  if (scene() && lod() != Lod::Far) {
    // Kept while over the page or the column (and the gap between them) of the module it shows.
    if (columnHover_.valid())
      if (const uint32_t n = pp.nodeOf(columnHover_); n != kNone) {
        Rect page, cell;
        if (lanePageRect(n, page) && spreadCellRect(n, SpreadButton::Tool, cell)) {
          const float x0 = cell.x0;
          float y1 = page.y1;
          for (uint32_t b = 0; b < kSpreadButtons; ++b)
            if (spreadCellRect(n, static_cast<SpreadButton>(b), cell)) y1 = std::max(y1, cell.y1);
          if (in(Rect{x0, page.y0, page.x1, y1})) now = columnHover_;
        }
      }
    // Shown by coming onto a module's page (never by the column's place alone: what it would cover stays reachable).
    if (!now.valid())
      for (uint32_t i = static_cast<uint32_t>(pp.nodes.size()); i-- > 0;) {
        Rect page;
        if (pp.nodes[i].maskLanes != 0 && lanePageRect(i, page) && in(page)) {
          now = pp.nodes[i].device;
          break;
        }
      }
  }
  if (now == columnHover_) return;
  columnHover_ = now;
  markDirty();
}

bool ProjectCanvas::spreadCellRect(uint32_t node, SpreadButton button, Rect& out) const {
  Rect page;
  if (!lanePageRect(node, page)) return false;
  const Node& n = view_.patch().nodes[node];
  if (button == SpreadButton::Reroll && spreadShapeShown(n.device) != doc::SpreadShape::Random) return false;
  const float cell = laneTabCellPx(node), gap = laneLine(laneScale(node));  // FD.13 / BR.W: the nominal cell (zoom × block scale)
  // Hitched to the page's left edge from its top; Clear and Re-roll a little apart from the tool and the shapes.
  const uint32_t i = static_cast<uint32_t>(button);
  const float y0 = page.y0 + cell * static_cast<float>(i) + (i >= static_cast<uint32_t>(SpreadButton::Clear) ? 3.0f * gap : 0.0f);
  out = Rect{page.x0 - cell - gap, y0, page.x0 - gap, y0 + cell};
  return true;
}

ProjectCanvas::SpreadHit ProjectCanvas::spreadButtonAt(Vec2 d) const {
  const ProjectPatch& pp = view_.patch();
  if (!scene() || lod() == Lod::Far) return {};
  auto in = [&](const Rect& r) { return d.x >= r.x0 && d.x < r.x1 && d.y >= r.y0 && d.y < r.y1; };
  for (uint32_t i = static_cast<uint32_t>(pp.nodes.size()); i-- > 0;) {
    if (pp.nodes[i].maskLanes == 0) continue;
    Rect r;
    for (uint32_t b = 0; b < kSpreadButtons; ++b)
      if (spreadButtonRect(i, static_cast<SpreadButton>(b), r) && in(r)) return {i, static_cast<SpreadButton>(b)};
  }
  return {};
}

doc::SpreadShape ProjectCanvas::spreadShapeShown(doc::DeviceId module) const {
  const std::optional<ViewContext::LaneSpreadTool> t = view_.context().laneSpreadTool();
  if (!t || t->module != module) return doc::SpreadShape::Even;
  if (t->last.valid())
    if (const doc::Project* p = view_.context().doc().get())
      if (const doc::Device* d = doc::findDevice(*p, t->last).device)
        if (const doc::LaneSpread sp = doc::controlSpread(*d, t->lastField); sp.on) return sp.shape;  // SL.5: a data knob's too
  return t->shape;
}

void ProjectCanvas::paintSpreadColumns(ui::PaintContext& ctx) {
  const ui::Theme& th = *ctx.res.theme;
  const ProjectPatch& pp = view_.patch();
  const ui::IRect clip = ui::intersect(ctx.clip, rect());
  const uint8_t layer = paintLayer();
  const Rgba page = ui::lerp(th.surface.panel, th.surface.raised, 0.3f);
  const Rgba edge = ui::lerp(th.surface.raised, th.circuit.symbolText, 0.25f);
  const Rgba back = ui::lerp(page, th.circuit.background, 0.45f);
  const Rgba accent = th.circuit.wireAudio;
  const doc::Project* doc = view_.context().doc().get();
  const std::optional<ViewContext::LaneSpreadTool> tool = view_.context().laneSpreadTool();
  for (uint32_t i = 0; i < pp.nodes.size(); ++i) {
    const Node& n = pp.nodes[i];
    if (n.maskLanes == 0 || liftLayerOf(i) != layer) continue;
    Rect first;
    if (!spreadButtonRect(i, SpreadButton::Tool, first)) continue;
    const float s = laneScale(i);  // FD.13 / BR.W: the column scales with the module (as the tabs): zoom × block scale
    const float lw = std::max(1.0f, std::round(s));
    const float radius = std::round(3.0f * s);
    const Rect whole{first.x0 - 2.0f, first.y0 - 2.0f, first.x1 + 2.0f, first.y0 + (first.y1 - first.y0) * 7.0f};
    if (!overlaps(whole, clip)) continue;
    const bool on = tool && tool->on && tool->module == n.device;
    const doc::SpreadShape shape = spreadShapeShown(n.device);
    const bool any = doc != nullptr && doc::moduleHasSpread(*doc, n.device);
    for (uint32_t b = 0; b < kSpreadButtons; ++b) {
      const SpreadButton button = static_cast<SpreadButton>(b);
      Rect r;
      if (!spreadButtonRect(i, button, r)) continue;
      const bool lit = (button == SpreadButton::Tool && on) ||
                       (button >= SpreadButton::Even && button <= SpreadButton::Scatter &&
                        static_cast<uint32_t>(shape) == b - static_cast<uint32_t>(SpreadButton::Even));
      const bool dim = button == SpreadButton::Clear && !any;
      const Rect cellR{r.x0 + lw, r.y0 + lw, r.x1 - lw, r.y1 - lw};
      Rgba fill = lit ? page : back;
      if (button == SpreadButton::Tool && on) fill = ui::lerp(page, accent, 0.35f);
      ctx.dl.addRoundedRectFilled({cellR.x0, cellR.y0 + lw, cellR.x1 + lw, cellR.y1 + 2.0f * lw}, radius, ui::rgba(0, 0, 0, 40));
      ctx.dl.addRoundedRectFilled(cellR, radius, fill);
      ctx.dl.addRoundedRectStroke(cellR, radius, lit ? th.text.primary : ui::mulAlpha(edge, 0.7f), lw);
      // The glyph, in the cell's middle 60 %.
      const Rgba ink = dim ? ui::mulAlpha(th.circuit.pinText, 0.45f) : lit ? th.circuit.symbolText : th.circuit.pinText;
      const float cx = (cellR.x0 + cellR.x1) * 0.5f, cy = (cellR.y0 + cellR.y1) * 0.5f;
      const float h = (cellR.x1 - cellR.x0) * 0.3f, dot = std::max(1.2f, std::round(1.4f * s));
      auto seg = [&](Vec2 a, Vec2 c) {
        const Vec2 pts[] = {a, c};
        ui::strokePolyline(ctx.dl, pts, ink, 1.2f * s);
      };
      auto dots = [&](const float (&x)[4], const float (&y)[4]) {
        for (int k = 0; k < 4; ++k) ctx.dl.addCircleFilled({cx + x[k] * h, cy + y[k] * h}, dot, button == SpreadButton::Tool ? ink : (lit ? accent : ink));
      };
      switch (button) {
        case SpreadButton::Tool:  // a fan: one point spread to a range
          for (const float x : {-1.0f, 0.0f, 1.0f}) seg({cx, cy + h}, {cx + x * h, cy - h * 0.7f});
          ctx.dl.addHLine(cx - h, cx + h, cy - h * 0.85f, on ? accent : ink, 1.2f * s);
          break;
        case SpreadButton::Even: dots({-1.0f, -0.333f, 0.333f, 1.0f}, {0.0f, 0.0f, 0.0f, 0.0f}); break;
        case SpreadButton::Random: dots({-0.9f, -0.15f, 0.25f, 0.95f}, {0.45f, -0.6f, 0.7f, -0.2f}); break;
        case SpreadButton::Scatter: dots({-0.85f, -0.45f, 0.3f, 0.75f}, {0.0f, 0.0f, 0.0f, 0.0f}); break;
        case SpreadButton::Clear:
          seg({cx - h * 0.7f, cy - h * 0.7f}, {cx + h * 0.7f, cy + h * 0.7f});
          seg({cx - h * 0.7f, cy + h * 0.7f}, {cx + h * 0.7f, cy - h * 0.7f});
          break;
        case SpreadButton::Reroll: {  // a circular arrow
          constexpr float kPi = 3.14159265f;
          ctx.dl.addArcStroke({cx, cy}, h * 0.8f, -0.4f * kPi, 1.3f * kPi, ink, 1.2f * s);
          const Vec2 tip{cx + h * 0.8f * std::cos(-0.4f * kPi), cy + h * 0.8f * std::sin(-0.4f * kPi)};
          ctx.dl.addTriangleFilled({tip.x - h * 0.45f, tip.y - h * 0.15f}, {tip.x + h * 0.3f, tip.y - h * 0.45f}, {tip.x + h * 0.1f, tip.y + h * 0.35f}, ink);
          break;
        }
      }
    }
  }
}

// FD.12: a left press on a cell of the spread column (Shift on Clear: every control of the module).
bool ProjectCanvas::spreadColumnPointer(const ui::PointerEvent& e) {
  ProjectPatchView& v = view_;
  // (SW-A-07: in a group panel and the free rack too.)
  if (e.type != ui::PointerType::Down || drag_ != Drag::None || e.button != ui::PointerButton::Left || (e.mods & ui::mod::kAlt)) return false;
  const SpreadHit h = spreadButtonAt(e.pos);
  if (!h.valid()) return false;
  if (tree()) tree()->setFocus(this);
  swallowUp_ = true;
  const doc::DeviceId module = v.patch().nodes[h.node].device;
  switch (h.button) {
    case SpreadButton::Tool: v.toggleSpreadTool(module); break;
    case SpreadButton::Even: (void)v.setSpreadShape(module, doc::SpreadShape::Even); break;
    case SpreadButton::Random: (void)v.setSpreadShape(module, doc::SpreadShape::Random); break;
    case SpreadButton::Scatter: (void)v.setSpreadShape(module, doc::SpreadShape::Scatter); break;
    case SpreadButton::Clear: (void)v.clearSpread(module, (e.mods & ui::mod::kShift) != 0); break;
    case SpreadButton::Reroll: (void)v.rerollSpread(module); break;
  }
  markDirty();
  return true;
}

void ProjectCanvas::paintOverlay(ui::PaintContext& ctx) {
  const ui::Theme& th = *ctx.res.theme;
  const ProjectPatch& pp = view_.patch();
  ui::DrawList& dl = ctx.dl;
  const float s = deviceScale();
  const float us = ctx.scale.factor;
  paintCrumbs(ctx);  // MX.18: the container path (inside a circuit area)
  // Gestures. TX.node-menu-fix1: a new connection is drawn as the real cable (the canvas's loose cable, over the
  // blocks); here only what it would connect to: a soft ring on the port or control it snapped to, or the block whose
  // params a drop on its body would offer.
  if ((drag_ == Drag::Wire && from_.valid()) || drag_ == Drag::BackWire) {
    const std::span<const graph::Point2> lp = looseCablePoints();
    const float cw = std::clamp(6.0f * s, 1.5f * us, 16.0f * us);
    if (looseCableSnapped() && !lp.empty()) {
      const Vec2 c = toDevice(lp.back());
      const ui::Rgba ring = th.circuit.selected;
      dl.addCircleFilled(c, 1.9f * cw + 3.0f * us, ui::mulAlpha(ring, 0.16f));
      dl.addCircleStroke(c, 1.9f * cw + 3.0f * us, ui::mulAlpha(ring, 0.85f), std::max(1.0f, std::round(1.5f * us)));
      // MX.17: the ghost of the input a release adds on a Math area's left edge: its point and "+ C".
      if (drag_ == Drag::BackWire && edgeGhost_.valid() && ctx.res.text != nullptr && ctx.res.uiFonts != nullptr) {
        dl.addCircleFilled(c, std::max(2.0f, 0.6f * cw), ring);
        const char label[4] = {'+', ' ', static_cast<char>('A' + edgeGhost_.letter), 0};
        const ui::FontId font = ctx.res.uiFonts->small;
        const float px = static_cast<float>(ctx.res.text->metrics(font).pixelSize);
        (void)ctx.res.text->draw(dl, font, {std::round(c.x + 1.9f * cw + 7.0f * us), std::round(c.y + 0.36f * px)}, label, ring);
      }
    } else if (drag_ == Drag::Wire && hoverClash_ != doc::WireClash::None) {
      // WI.3: the no-drop state: the pin or control the cable would have joined (its declared type clashes), ringed in
      // the error colour; a mixer by its outline.
      const ui::Rgba bad = th.code.error;
      const float lw = std::max(1.0f, std::round(1.5f * us));
      std::optional<graph::Point2> at;
      if (const PinHit pin = pinAt(last_); pin.valid() && pin.input && pin.node < pp.nodes.size()) {
        at = portWorld(pin.node, pin.port, true);
      } else if (const FaceParamHit fh = faceParamAt(last_); !fh.param.empty()) {
        at = faceControlPoint(fh.node, fh.param, portWorld(from_.node, from_.port, false));
      }
      if (at) {
        const Vec2 c = toDevice(*at);
        dl.addCircleFilled(c, 1.9f * cw + 3.0f * us, ui::mulAlpha(bad, 0.16f));
        dl.addCircleStroke(c, 1.9f * cw + 3.0f * us, ui::mulAlpha(bad, 0.9f), lw);
      } else if (const uint32_t target = wireDropAt(last_); target != kNone) {
        const Node& tn = pp.nodes[target];
        dl.addRoundedRectStroke(deviceRect(tn.x - 2.0f, tn.y - 2.0f, tn.w + 4.0f, tn.h + 4.0f), 4.0f * us, ui::mulAlpha(bad, 0.8f), lw);
      }
    } else if (drag_ == Drag::Wire && wireRefusal(last_) == nullptr) {
      const uint32_t target = wireDropAt(last_);
      if (target != kNone && target != from_.node && pp.nodes[target].kind == NodeKind::Device) {
        const Node& tn = pp.nodes[target];
        dl.addRoundedRectStroke(deviceRect(tn.x - 2.0f, tn.y - 2.0f, tn.w + 4.0f, tn.h + 4.0f), 4.0f * us, ui::mulAlpha(th.circuit.selected, 0.7f),
                                std::max(1.0f, std::round(1.5f * us)));
      }
    }
  }
  // bug-wire-cut: a hanging half snapped onto what a click connects it to: the same soft ring.
  if (drag_ == Drag::Cut)
    for (const uint32_t slot : {kCutSourceSlot, kCutTargetSlot}) {
      const std::span<const graph::Point2> lp = looseCablePoints(slot);
      if (!looseCableSnapped(slot) || lp.empty()) continue;
      const float cw = std::clamp(6.0f * s, 1.5f * us, 16.0f * us);
      const Vec2 c = toDevice(lp.back());
      dl.addCircleFilled(c, 1.9f * cw + 3.0f * us, ui::mulAlpha(th.circuit.selected, 0.16f));
      dl.addCircleStroke(c, 1.9f * cw + 3.0f * us, ui::mulAlpha(th.circuit.selected, 0.85f), std::max(1.0f, std::round(1.5f * us)));
    }
  if (drop_.node != kNone) paintDrop(ctx);  // CD.1
  if (drag_ == Drag::Resize) {  // TX.resize: the block's outline and its scale at its bottom-right corner
    uint32_t rn = resizeTrack_.valid() ? kNone : pp.nodeOf(resizeDevice_);
    if (const uint32_t b = resizeTrack_.valid() ? pp.bandOf(resizeTrack_) : kNone; b != kNone) rn = pp.bands[b].mixer;  // TL.4
    if (rn != kNone) {
      const Node& n = pp.nodes[rn];
      const Rect r = snapRect(deviceRect(n.x, n.y, n.w, n.h));
      dl.addRectStroke(r, th.circuit.selected, std::max(1.0f, std::round(us)));
      if (ctx.res.uiFonts != nullptr && ctx.res.text != nullptr) {
        char buf[16];
        const float k = resizeTrack_.valid() ? n.scale : view_.blockScale(resizeDevice_);  // TX.group-resize: a group's factor
        std::snprintf(buf, sizeof buf, "%d %%", static_cast<int>(std::lround(k * 100.0f)));
        const ui::FontId font = ctx.res.uiFonts->small;
        const int32_t tw = ctx.res.text->shape(font, buf).advance;
        const int32_t pad = static_cast<int32_t>(5.0f * us), lh = static_cast<int32_t>(std::round(15.0f * us));
        const ui::IRect box{static_cast<int32_t>(r.x1) - tw - 2 * pad, static_cast<int32_t>(r.y1) + 4, tw + 2 * pad, lh};
        paint::box(dl, box, 3.0f * us, th.circuit.probeBg, th.circuit.probeGrid);
        paint::text(ctx, font, {box.x + pad, box.y, tw, lh}, buf, th.circuit.probeText, ui::TextAlign::Left);
      }
    }
  }

  // TX.lane-drop: the ghost clips of files dragged over a lane.
  view_.paintLaneDrop(ctx);
  // SM.8: where a dragged sample's sampler goes (or the Sampler whose sample it replaces).
  view_.paintSampleDrop(ctx);
  // TL.3: the automation wire from the last pressed control to its sub-lane.
  view_.paintAutomationWire(ctx);
  // GU.5: the link lines from the panel windows' elements to their controls, and the selected control's ring.
  view_.paintPanelLinks(ctx);

  // TX.node-menu-fix1: while the node menu is open, where its choice goes: a small ring and dot in the accent.
  if (const std::optional<graph::Point2>& mk = view_.spawnMark()) {
    const Vec2 c = toDevice(*mk);
    const ui::Rgba a = th.face.signal;
    dl.setBlend(ui::BlendMode::Additive);
    dl.addBlob(c, 16.0f * us, ui::setAlpha(th.face.glow, 0.45f));
    dl.setBlend(ui::BlendMode::Alpha);
    dl.addCircleStroke(c, 7.0f * us, a, std::max(1.0f, 1.5f * us));
    dl.addCircleFilled(c, 2.0f * us, a);
  }

  // The hovered wire's readout, at the pointer.
  readoutBox_ = {};
  const ProjectPatchView::Readout& ro = view_.readout();
  if (ro.edge != kNone && drag_ == Drag::None && ctx.res.uiFonts != nullptr && ctx.res.text != nullptr) {
    ui::TextSystem& ts = *ctx.res.text;
    const ui::FontId font = ctx.res.uiFonts->small;
    const int32_t w1 = ts.shape(font, ro.title).advance, w2 = ts.shape(font, ro.value).advance;
    const int32_t pad = static_cast<int32_t>(6.0f * us), lh = static_cast<int32_t>(std::round(15.0f * us));
    const int32_t bw = std::max(w1, w2) + 2 * pad, bh = 2 * lh + pad;
    int32_t x = static_cast<int32_t>(pointer_.x) + static_cast<int32_t>(14.0f * us), y = static_cast<int32_t>(pointer_.y) + static_cast<int32_t>(14.0f * us);
    x = std::min(x, rect().right() - bw - 2);
    y = std::min(y, rect().bottom() - bh - 2);
    const ui::IRect box{x, y, bw, bh};
    readoutBox_ = box;
    paint::box(dl, box, 3.0f * us, th.circuit.probeBg, th.circuit.probeGrid);
    paint::text(ctx, font, {x + pad, y + pad / 2, bw - 2 * pad, lh}, ro.title, th.circuit.probeText, ui::TextAlign::Left);
    paint::text(ctx, font, {x + pad, y + pad / 2 + lh, bw - 2 * pad, lh}, ro.value, th.circuit.probeTrace, ui::TextAlign::Left);
  }
}

// ---- input ----------------------------------------------------------------------------------------------------------

// BR.U: the readout's text changed (a level, at the readout rate while its wire is hovered): its box repaints — as last
// painted, with room for a text a few characters longer — not the whole canvas.
void ProjectCanvas::damageReadout() {
  ui::UiTree* tr = tree();
  if (tr == nullptr || readoutBox_.w <= 0 || readoutBox_.h <= 0) {
    markDirty();
    return;
  }
  const float us = tr->scale();
  const ui::IRect r = rect();
  const float x0 = static_cast<float>(std::max(r.x, readoutBox_.x - 2)), y0 = static_cast<float>(std::max(r.y, readoutBox_.y - 2));
  // (A longer text moves the box left at the canvas's right edge: both ways.)
  const float grow = 96.0f * us;
  const float x1 = static_cast<float>(std::min(r.right(), readoutBox_.right() + 2)) + grow, y1 = static_cast<float>(std::min(r.bottom(), readoutBox_.bottom() + 2));
  tr->damage().add({std::max(static_cast<float>(r.x), x0 - grow), y0, std::min(static_cast<float>(r.right()), x1), y1});
}

// BR.AJ: the middle drag over a band's lane moves the shared time window sideways (as the arrangement's pan) and the
// canvas up and down; elsewhere the world, as the circuit canvas.
bool ProjectCanvas::panBegin(ui::Vec2 pos) {
  panLane_ = view_.laneAt(pos) != kNone;
  return CircuitCanvas::panBegin(pos);
}

void ProjectCanvas::panBy(ui::Vec2 d) {
  if (!panLane_) {
    CircuitCanvas::panBy(d);
    return;
  }
  if (d.x != 0.0f) view_.scrollLanesPx(-static_cast<double>(d.x));
  if (d.y != 0.0f) CircuitCanvas::panBy(0.0f, d.y);
}

bool ProjectCanvas::onPointer(const ui::PointerEvent& e) {
  hoverWarnMark(e);  // BR21.D: a warning mark's reason pops up above it
  if (e.type == ui::PointerType::Down && e.button == ui::PointerButton::Middle) return false;  // BR.AJ: the tree's pan
  ProjectPatchView& v = view_;
  const ProjectPatch& pp = v.patch();
  const float us = tree() ? tree()->scale() : 1.0f;
  // MD.5: a click here re-asserts this view's modulation focus when another view has set it since (the Device view's
  // cable layer): a click on the block that is already selected changes no selection, so nothing else would (a few
  // compares when the focus is still this view's).
  if (e.type == ui::PointerType::Up && e.button == ui::PointerButton::Left) v.syncModulationFocus();
  // MX.18: a press on a crumb of the container path goes there.
  if (drag_ == Drag::None && e.type == ui::PointerType::Down && e.button == ui::PointerButton::Left)
    if (const int32_t c = crumbAt(e.pos); c >= 0) {
      if (tree()) tree()->setFocus(this);
      (void)v.goToCrumb(static_cast<size_t>(c));
      swallowUp_ = true;
      return true;
    }
  // SV.1b: in MIDI Map mode a press lets go of the picked control before it picks its own (below, or a face's): what is
  // ringed is what Delete is for.
  if (e.type == ui::PointerType::Down && e.button == ui::PointerButton::Left && v.context().midiMapMode() && !v.embedded())
    v.context().setMidiMapTarget(std::nullopt);
  if (e.type == ui::PointerType::Move || e.type == ui::PointerType::Down) {
    if (v.readout().edge != kNone && (e.pos.x != pointer_.x || e.pos.y != pointer_.y)) markDirty();
    pointer_ = e.pos;
    if (drag_ == Drag::None) hoverSpreadColumn(e.pos);  // SW-A-06
    if (drag_ == Drag::None) {  // BP.1: a compact face's Bypass button shows while the pointer is over it
      uint32_t h = kNone;
      if (scene() && rect().contains(e.pos))
        if (const uint32_t n = nodeAt(e.pos); n != kNone && view_.patch().nodes[n].bypassHover) h = n;
      if (h != bypassHover_) {
        bypassHover_ = h;
        markDirty();
      }
    }
    // FD.13: the info line names the lane tab or Spread cell under the pointer: a new one re-reads info().
    if (drag_ == Drag::None) {
      uint64_t key = 0;
      if (const SpreadHit sh = spreadButtonAt(e.pos); sh.valid()) key = (uint64_t{1} << 62) | (uint64_t{sh.node} << 8) | static_cast<uint8_t>(sh.button);
      else if (const LaneTabHit th = laneTabAt(e.pos); th.valid()) key = (uint64_t{2} << 62) | (uint64_t{th.node} << 8) | th.lane;
      else if (const uint32_t pg = lanePageAt(e.pos); pg != kNone) key = (uint64_t{3} << 62) | (uint64_t{pg} << 8);
      else if (const uint32_t bp = bypassAt(e.pos); bp != kNone) key = (uint64_t{1} << 61) | (uint64_t{bp} << 8);  // BP.1
      else if (const ChainButton cb = chainButtonAt(e.pos); cb.node != kNone) key = (uint64_t{3} << 61) | (uint64_t{cb.node} << 8) | (cb.solo ? 1u : 0u);  // SV.2
      if (key != laneInfoKey_) {
        laneInfoKey_ = key;
        infoChanged();
      }
    }
  }
  if (!scene()) return CircuitCanvas::onPointer(e);
  // bug-wire-cut: a cut cable's halves hang on the pointer (no button held): a left click connects one (or, on empty
  // canvas, lets go), a right click lets go; the moves draw them; the wheel and a middle drag still zoom and pan.
  if (drag_ == Drag::Cut) {
    if (e.type == ui::PointerType::Down && (e.button == ui::PointerButton::Left || e.button == ui::PointerButton::Right)) {
      swallowUp_ = true;
      last_ = e.pos;
      if (e.button == ui::PointerButton::Left) cutPress(e.pos);
      else endCut(true);
      return true;
    }
    if (e.type == ui::PointerType::Up && swallowUp_) {
      swallowUp_ = false;
      return true;
    }
    const bool taken = CircuitCanvas::onPointer(e);
    if (e.type == ui::PointerType::Move || e.type == ui::PointerType::Wheel) {
      last_ = e.pos;
      updateCut(e.pos);
      markDirty();  // (the snap ring, as a drawn-out cable's)
    }
    return taken || e.type == ui::PointerType::Move;
  }
  // FD.5 / FD.11: the lane tabs over a module on a lane cable (outside its block: before everything a block takes).
  if (drag_ == Drag::None && e.type == ui::PointerType::Down && laneTabPointer(e)) return true;
  if (drag_ == Drag::None && e.type == ui::PointerType::Down && spreadColumnPointer(e)) return true;  // FD.12
  // FD.10: a left press on empty canvas (no block, no face, no cable; a band's lane counts as empty) ends the lane tab:
  // the controls show All again. The press goes on to whatever it does there.
  // SW-A-24: not an Alt press (a pan: the page stays).
  if (drag_ == Drag::None && e.type == ui::PointerType::Down && e.button == ui::PointerButton::Left && !(e.mods & ui::mod::kAlt) &&
      v.context().laneTab() && nodeAt(e.pos) == kNone && lanePageAt(e.pos) == kNone && !faceTakes(e.pos) &&
      hitTest(e.pos).kind != circuit::CanvasHit::Kind::Wire)
    v.context().setLaneTab(std::nullopt);
  // TX.resize: S + a left press on a block resizes it (before its face's controls: S-drag over a knob scales the block);
  // S + double-click gives it its own size again.
  if (drag_ == Drag::None && e.type == ui::PointerType::Down && e.button == ui::PointerButton::Left &&
      !(e.mods & ui::mod::kAlt) && resizeHeld())
    if (const uint32_t node = resizableAt(e.pos); node != kNone) {
      if (tree()) tree()->setFocus(this);
      const Node& n = pp.nodes[node];
      const bool mixer = n.kind == NodeKind::Mixer && n.band < pp.bands.size();  // TL.4
      if (e.clickCount >= 2) {
        if (mixer) (void)v.setMixerScale(pp.bands[n.band].track, v.mixerBaseScale());
        else (void)v.setBlockScale(n.device, 1.0f);
        return true;
      }
      drag_ = Drag::Resize;
      resizeDevice_ = mixer ? doc::DeviceId{} : n.device;
      resizeTrack_ = mixer ? pp.bands[n.band].track : doc::TrackId{};
      resizeK0_ = mixer ? n.scale : v.blockScale(n.device);  // TX.group-resize: an opened group's is its contents' factor
      resizeW0_ = n.w;
      resizeH0_ = n.h;
      // BR.H: an opened group's frame keeps its top-left while it scales (as a block's), its contents with it.
      resizeFrame_ = n.group && n.groupOpen && !mixer;
      resizeX0_ = n.x;
      resizeY0_ = n.y;
      press_ = last_ = e.pos;
      markDirty();
      return true;
    }
  // DT.3: a press on the left / right edge of a block whose face stretches drags that edge (before the face's controls).
  bool stretchLeft = false;
  if (drag_ == Drag::None && e.type == ui::PointerType::Down && e.button == ui::PointerButton::Left && !(e.mods & ui::mod::kAlt))
    if (const uint32_t node = stretchEdgeAt(e.pos, &stretchLeft); node != kNone) {
      const bool left = stretchLeft;
      const Node& n = pp.nodes[node];
      const Face* f = stretchFace(node);
      if (tree()) tree()->setFocus(this);
      drag_ = Drag::Stretch;
      stretchDevice_ = n.device;
      stretchLeft_ = left;
      stretchW0_ = f->worldSize().x;
      stretchK_ = std::max(n.scale, 1e-3f);
      stretchRight_ = n.x + n.w;
      const auto& nudges = v.context().store().view().patchNudges;
      const auto it = nudges.find(n.device.value);
      stretchNudge0_ = it == nudges.end() ? 0.0f : it->second.dx;
      (void)v.context().store().beginGesture("Stretch Module");
      press_ = last_ = e.pos;
      markDirty();
      return true;
    }
  // TX.node-menu: a cable held after a Ctrl-release: a click wires the next target (Ctrl+click keeps it), a right click
  // or a click on nothing drops it.
  if (sticky_ && e.type == ui::PointerType::Down) {
    if (e.button != ui::PointerButton::Left) {
      endMergeEdge();  // BR.AB
      sticky_ = false;
      drag_ = Drag::None;
      from_ = {};
      clearLooseCable();
      markDirty();
      return true;
    }
    swallowUp_ = true;
    endMergeEdge();  // BR.AB
    const bool keep = (e.mods & ui::mod::kCtrl) != 0;
    const doc::Snapshot before = v.context().doc();
    menuFromDrop_ = false;
    finishWire(e.pos);
    sticky_ = keep && v.context().doc() != before && resolveSource();
    drag_ = sticky_ ? Drag::Wire : Drag::None;
    if (!menuFromDrop_) dropLooseCable();
    if (sticky_) updateLoose(e.pos);
    else from_ = {};
    markDirty();
    return true;
  }
  if (swallowUp_ && e.type == ui::PointerType::Up) {
    swallowUp_ = false;
    return true;
  }
  // BP.1: a module's Bypass button (before its face's controls: the button sits over the face's corner).
  if (drag_ == Drag::None && e.type == ui::PointerType::Down && e.button == ui::PointerButton::Left && !(e.mods & ui::mod::kAlt))
    if (const uint32_t b = bypassAt(e.pos); b != kNone) {
      if (tree()) tree()->setFocus(this);
      (void)v.bypassPress(b);
      swallowUp_ = true;
      markDirty();
      return true;
    }
  if (drag_ == Drag::None && chainPointer(e)) return true;  // SV.2: a chain's M and S
  if (drag_ == Drag::None && e.type == ui::PointerType::Down && e.button == ui::PointerButton::Left && !(e.mods & ui::mod::kAlt) &&
      !(e.mods & ui::mod::kCtrl) && backWireHeld() && pressBackWire(e))  // (Ctrl+W is the circuit key)
    return true;
  // TL.1: a face over a lane (a block, or its open popup reaching down over it) keeps the pointer.
  // FD.13: and so does a module's page stack (drawn over the lane: the module's plate).
  const bool onHeader = columnBandAt(e.pos) != kNone && nodeAt(e.pos) == kNone;  // CI.2: it covers the blocks under it
  const bool overFace = !onHeader && drag_ == Drag::None && e.type != ui::PointerType::Wheel && (faceTakes(e.pos) || lanePageAt(e.pos) != kNone);
  if (overFace && e.type == ui::PointerType::Down) laneFocus_ = false;  // a press elsewhere: the canvas's keys again
  // RT.3: a press on an Audio In terminal's chip opens its Audio From menu (a cable is drawn onto it from an output).
  if (!overFace && drag_ == Drag::None && e.type == ui::PointerType::Down &&
      (e.button == ui::PointerButton::Left || e.button == ui::PointerButton::Right) && !(e.mods & ui::mod::kAlt))
    if (const uint32_t ai = audioInAt(e.pos); ai != kNone) {
      if (tree()) tree()->setFocus(this);
      (void)v.openAudioInMenu(ai, e.pos);
      swallowUp_ = true;
      return true;
    }
  if (!overFace && laneEdgePointer(e)) return true;  // TL.1: a lane's edges (resize, cable taps), the fold, the time wheel
  if (!overFace && laneRulerPointer(e)) return true;  // TL.4: a lane's scrub ruler (under its top edge)
  // CB.1: a free segment of an orthogonal cable crossing a lane is the cable's (it is drawn over the lane, the cursor
  // says so): before the lane's own editing.
  if (!overFace && drag_ == Drag::None && e.type == ui::PointerType::Down && e.button == ui::PointerButton::Left && !(e.mods & ui::mod::kAlt) &&
      v.laneAt(e.pos) != kNone && (nodeAt(e.pos) == kNone || pp.nodes[nodeAt(e.pos)].kind == NodeKind::Lane) && routePress(e)) {
    if (tree()) tree()->setFocus(this);
    return true;
  }
  if (!overFace && lanePointer(e)) return true;  // TX.lane-edit: a lane is the arrangement's editing surface
  // MM.1: in MIDI Map mode a press on a control (a face's or panel's knob, a value block) picks it for the next
  // controller (ViewContext::setMidiMapTarget) instead of moving it; a press elsewhere clears the pick.
  if (v.context().midiMapMode() && drag_ == Drag::None && e.type == ui::PointerType::Down &&
      e.button == ui::PointerButton::Left && !v.embedded()) {
    doc::Binding ctl = v.controlAt(e.pos);
    if (const FaceParamHit fh = faceParamAt(e.pos); fh.param == doc::kGroupMixSetting && fh.node < v.scene().modelNode.size())
      ctl = v.makeOfferedMix(pp.nodes[v.scene().modelNode[fh.node]].device);  // BR22.B: the offered bar: its block first
    if (ctl.kind == doc::BindingKind::Control && ctl.meta.empty() && ctl.device.valid()) {
      v.context().setMidiMapTarget(ViewContext::MidiMapTarget::device(ctl.device, ctl.name));
      if (tree()) tree()->setFocus(this);
      swallowUp_ = true;
      markDirty();
      return true;
    }
  }
  // GU.5: a left press selects the control under it (a face's or panel's, a param pin, a value block): what P sends.
  // MD.3: not a press on a control's modulation range (its ring / band: the cable's depth, not the control).
  if (drag_ == Drag::None && e.type == ui::PointerType::Down && e.button == ui::PointerButton::Left && !(e.mods & ui::mod::kAlt) &&
      !v.embedded() && !faceDepthAt(e.pos)) {
    doc::Binding ctl = v.controlAt(e.pos);
    // TL.2: a press on a control (a face's or panel's, a value block; not a param pin: that press draws a cable) shows its
    // automation sub-lane under its band's lane (and its lane in the arrangement).
    if (ctl.bound() && (!faceParamAt(e.pos).param.empty() || !pinAt(e.pos).valid())) (void)v.showControlAutomation(ctl);
    v.automationWirePress(nodeAt(e.pos), ctl);  // TL.3: a press elsewhere ends the automation wire
    v.setSelectedControl(std::move(ctl));
  }
  // BR.tuning-outside: an opened tuning block's Wheel button grows it to the full wheel or back (before its face: the
  // toggle re-lays out and replaces the face, which must not happen inside its own dispatch).
  if (drag_ == Drag::None && e.type == ui::PointerType::Down && e.button == ui::PointerButton::Left && tuningWheelPress(e.pos)) return true;
  const bool toFaces = drag_ == Drag::None;
  if (toFaces && facePointer(e)) return true;  // TMM.4: a face's control (its drag, hover, wheel)
  const FacesDone facesDone(*this, e, toFaces);  // BR.U: CircuitCanvas::onPointer below does not hand it over again
  switch (e.type) {
    case ui::PointerType::Wheel: return CircuitCanvas::onPointer(e);  // (over a lane: laneEdgePointer)
    case ui::PointerType::Down: {
      if (e.button == ui::PointerButton::Right) {
        if (tree()) tree()->setFocus(this);
        const circuit::CanvasHit hit = hitTest(e.pos);
        if (hit.kind == circuit::CanvasHit::Kind::Wire && hit.index < v.scene().modelEdge.size() && v.scene().modelEdge[hit.index] != kNone) {
          if (v.openWireMenu(v.scene().modelEdge[hit.index], e.pos) != nullptr) return true;
        }
        if (const uint32_t at = nodeAt(e.pos), n = at != kNone ? at : lanePageAt(e.pos); n != kNone) {  // FD.13: its page too
          (void)v.openNodeMenu(n, e.pos);
          return true;
        }
        if (v.freeRack()) {  // TX.free-rack: empty space is the rack's (Add Free Device, Zoom to Fit)
          (void)v.openRackMenu(e.pos);
          return true;
        }
        if (const uint32_t b = bandAt(e.pos); b != kNone) {
          (void)v.openBandMenu(b, e.pos);
          return true;
        }
        if (!v.embedded()) (void)v.openSpaceMenu(e.pos);  // CV.2
        return true;
      }
      if (e.button != ui::PointerButton::Left || (e.mods & ui::mod::kAlt)) return CircuitCanvas::onPointer(e);
      if (tree()) tree()->setFocus(this);
      // FD.13: a press on a module's page stack (its plate around the block) is a press on the module.
      const uint32_t onPage = lanePageAt(e.pos);
      uint32_t node = onPage != kNone ? onPage : nodeAt(e.pos);
      // MD.3: a cable inside an opened capsule (a module's Envelope into its Wavetable's Fold) is the cable's: selected
      // (its ranges lit, its menu), not the capsule (a press on the capsule's empty inside still is the group's).
      if (node != kNone && pp.nodes[node].group && pp.nodes[node].groupOpen && edgeAt(e.pos) != kNone && !pinAt(e.pos).valid())
        node = kNone;
      // CB.1: a free segment of an orthogonal cable (not over a closed block: that press is the block's): a drag moves
      // it, a double-click returns it to its automatic place; the press selects the cable as any press on one.
      // MX.18: and inside a circuit area (the press is over the module that holds it: its interior's cables are hit before
      // it, as an opened group's are).
      if (cablesUnder(node, e.pos) && routePress(e)) return true;
      // PS.1: its preset's name in the title strip: the list, under it.
      if (const doc::DeviceId g = presetSlotAt(e.pos); g.valid()) {
        const Rect b = presetSlots_.at(g.value);
        (void)openPresetMenu(v.context(), *this, {b.x0, b.y1}, g);
        return true;
      }
      // GU.5: an opened capsule's panel-window button.
      if (node != kNone && pp.nodes[node].group && pp.nodes[node].groupOpen && !v.embedded() &&
          deviceScale() * metrics::kCapsuleTitle >= 12.0f) {
        const LaneRect br = ProjectPatchView::panelButtonRect(pp.nodes[node]);
        const graph::Point2 w = toWorld(e.pos);
        if (w.x >= br.x0 && w.x <= br.x1 && w.y >= br.y0 && w.y <= br.y1) {
          (void)v.togglePanelWindow(pp.nodes[node].device);
          return true;
        }
      }
      // TX.orbit-ports: a double-click on a pinned main port returns it to following its cables (GU.5b: before the
      // group's block, whose rect holds the ports of its round panel).
      if (e.clickCount >= 2)
        if (const PinHit pin = pinAt(e.pos); pin.valid() && portOrbits(pp.nodes[pin.node], pin.port, pin.input)) {
          if (pp.nodes[pin.node].kind == NodeKind::Device) (void)v.unpinPort(pp.nodes[pin.node].device, pin.input);
          return true;
        }
      // TX.groups: a group's capsule — double-click its title strip to close it; a press on its frame selects the group
      // (an opened capsule is no scene node) and drags or nudges it as a block. A closed group opens only from its menu
      // (Open Group): a double-click on it does nothing, so a module is not opened by accident.
      // TX.ports-always: a port over the capsule (the main ports of a block inside it orbit its outline, off the block) is
      // the port's.
      // BR.patch-io: and so is a socket on its frame (its own port and its terminal's).
      bool portOverCapsule = false;
      if (node != kNone && pp.nodes[node].group && pp.nodes[node].groupOpen)
        if (const PinHit pin = pinAt(e.pos); pin.valid()) portOverCapsule = true;
      if (node != kNone && pp.nodes[node].group && !portOverCapsule) {
        const Node& n = pp.nodes[node];
        const doc::DeviceId g = n.device;
        if (e.clickCount >= 2 && n.groupOpen) {
          if (capsuleTitleAt(n, e.pos)) v.setGroupOpen(g, false);
          return true;
        }
        if (n.groupOpen && interiorAt(node, e.pos)) {
          // BR23.A (ticket 2026-12-22_17-17-46): inside it a drag draws a selection box; a click selects the group.
          press_ = last_ = e.pos;
          if ((e.mods & (ui::mod::kShift | ui::mod::kCtrl)) == 0) {
            clearSelection();
            v.selectGroup(g);
          }
          beginBand(e);
          return true;
        }
        if (n.groupOpen) {
          clearSelection();
          v.selectGroup(g);
          press_ = last_ = e.pos;
          drag_ = (e.mods & ui::mod::kCtrl) ? Drag::Nudge : Drag::MaybeMoveDevice;
          dragNode_ = node;
          dragBand_ = kNone;
          dragDevices_.assign(1, g);  // TX.block-drag: the capsule, its contents with it
          return true;
        }
      }
      v.selectGroup({});
      // TX.orbit-ports: a double-click on a pinned main port returns it to following its cables.
      if (e.clickCount >= 2)
        if (const PinHit pin = pinAt(e.pos); pin.valid() && portOrbits(pp.nodes[pin.node], pin.port, pin.input)) {
          if (pp.nodes[pin.node].kind == NodeKind::Device) (void)v.unpinPort(pp.nodes[pin.node].device, pin.input);
          return true;
        }
      if (e.clickCount >= 2) {
        // T5.x-one-circuit: a clip in a lane opens its editor (the piano roll, an audio clip's Clip View).
        if (const doc::ClipRef ref = v.laneClipAt(e.pos); ref.clip.valid()) {
          v.openClip(ref);
          return true;
        }
        if (node != kNone && pp.nodes[node].kind == NodeKind::Mixer) {
          const doc::TrackId t = pp.bands[pp.nodes[node].band].track;
          v.setMixerExpanded(t, !v.mixerExpanded(t));
          return true;
        }
        // BR.tuning-block: a double-click on a tuning block (closed: anywhere; opened: its header, outside the wheel's
        // controls) opens it in place to its MOS wheel, or closes it.
        if (node != kNone && pp.nodes[node].kind == NodeKind::Tuning && pp.nodes[node].band < pp.bands.size()) {
          const doc::TrackId t = pp.bands[pp.nodes[node].band].track;
          v.setTuningOpen(t, !v.tuningOpen(t));
          return true;
        }
        // GL.2: a double-click on a groove block (closed: anywhere; opened: its header strip) opens or closes it.
        if (node != kNone && pp.nodes[node].kind == NodeKind::Groove && pp.nodes[node].band < pp.bands.size()) {
          const doc::TrackId t = pp.bands[pp.nodes[node].band].track;
          v.setGrooveOpen(t, !v.grooveOpen(t));
          return true;
        }
        // PB.4: a double-click on a plugin block opens its editor (as its face's "Open editor").
        if (node != kNone && pp.nodes[node].kind == NodeKind::Device && pp.nodes[node].pluginFace) {
          openPluginEditor(v.context(), pp.nodes[node].device);
          return true;
        }
        // MX.18: a double-click on a circuit area (its background, or anywhere on it while what is inside is too small
        // to edit: the press is the module's then) shows that interior whole; on the root's own background: it again.
        if (node != kNone && pp.nodes[node].circuit) {
          const graph::Point2 w = toWorld(e.pos);
          const Node& n = pp.nodes[node];
          if (w.x >= n.areaX && w.x <= n.areaX + n.areaW && w.y >= n.areaY && w.y <= n.areaY + n.areaH) {
            (void)v.enterInterior(n.device);
            return true;
          }
        }
        if (node == kNone && pp.rooted) {
          (void)v.enterInterior(v.root());
          return true;
        }
        if (node == kNone) {
          if (v.embedded()) v.fitAll();  // TX.groups / TX.free-rack: an embedded canvas has no band to open
          else if (const uint32_t b = bandAt(e.pos); b != kNone) v.focusBand(pp.bands[b].track);  // FD.9: framed, nothing opens
          else v.fitAll();
          return true;
        }
        return true;
      }
      press_ = last_ = e.pos;
      // TX.orbit-ports: an orbiting main port — a drag along the block's edge slides it there (pinned on release; an
      // output's drag away from the block draws a cable as before).
      portMaybe_ = portMoved_ = portWire_ = false;
      if (const PinHit pin = pinAt(e.pos); pin.valid() && portOrbits(pp.nodes[pin.node], pin.port, pin.input)) {
        port_ = pin;
        portPin_ = scenePin(pin.node, pin.port, pin.input);
        if (portPin_ != kNone && pinOrbits(portPin_)) {
          portAngle_ = portAngle(portPin_);
          if (pin.input) {
            drag_ = Drag::Port;
            return true;
          }
          portMaybe_ = true;  // and on into the output's cable below
        } else {
          portPin_ = kNone;
        }
      }
      // MX.17: an input pin that sits still: a backwards cable out of it (as W + press draws one).
      if (const PinHit pin = pinAt(e.pos); pin.valid() && pin.input && pin.node < pp.nodes.size() && drag_ == Drag::None &&
                                           !portOrbits(pp.nodes[pin.node], pin.port, true) && pressBackWire(e)) {
        backPlain_ = true;
        return true;
      }
      // An output pin: a new wire (a device's export or a note output → a param; a mixer's out / send → a Σ).
      if (const PinHit pin = pinAt(e.pos); pin.valid() && !pin.input) {
        const Node& n = pp.nodes[pin.node];
        if (wireSource(pp, n)) {
          drag_ = Drag::Wire;
          from_ = pin;
          laneStart_.reset();  // TL.1: from a pin (not a lane's edge)
          v.pendingTap_.reset();
          wireCursor_ = ui::Cursor::Crosshair;
          hoverClash_ = doc::WireClash::None;
          updateLoose(e.pos);  // TX.node-menu-fix1: the real cable comes out of the port
          markDirty();
          return true;
        }
        if (portMaybe_) {  // an output that draws no cable (none can start there): it only slides
          portMaybe_ = false;
          drag_ = Drag::Port;
          return true;
        }
      }
      // A band's title strip: nudge the band (TX.free-rack: the rack's band is only the space around its blocks).
      if (node == kNone && !v.freeRack()) {
        if (const uint32_t b = bandAt(e.pos); b != kNone) {
          const graph::Point2 w = toWorld(e.pos);
          if (const LaneRect tr = bandTitleRect(pp.bands[b]); w.y <= tr.y1 && w.x >= tr.x0 && (!pp.bands[b].folded || w.x <= tr.x1)) {
            drag_ = Drag::Nudge;
            headerClick_ = false;
            headerMods_ = e.mods;
            dragBand_ = b;
            dragNode_ = kNone;
            dragDevices_.clear();  // TX.block-drag: the band's nodes are lifted (buildLift)
            return true;
          }
        }
      }
      // TX.mixer-look: a mixer pressed outside its controls (its face took those): dragged, it is placed where it is
      // dropped (drawn at the pointer meanwhile, like a block).
      if (node != kNone && pp.nodes[node].kind == NodeKind::Mixer && pp.mixerColumn) return true;  // CI.2: its place is the column
      if (node != kNone && pp.nodes[node].kind == NodeKind::Mixer && !v.freeRack()) {
        drag_ = Drag::MaybeMoveMixer;
        dragNode_ = node;
        dragBand_ = kNone;
        dragDevices_.clear();  // the mixer alone is lifted (buildLift: dragNode_)
        return true;
      }
      // BR23.A: the background of a circuit area (a Math module's inside), as an opened group's: a drag draws a selection
      // box over its inner modules, a click selects the module.
      if (onPage == kNone && node != kNone && interiorAt(node, e.pos) && !pinAt(e.pos).valid()) {
        if ((e.mods & (ui::mod::kShift | ui::mod::kCtrl)) == 0) (void)CircuitCanvas::onPointer(e);  // select it
        beginBand(e);
        return true;
      }
      if (node != kNone && pp.nodes[node].kind == NodeKind::Device) {
        if (e.mods & ui::mod::kCtrl) {  // Ctrl+drag nudges the block; a Ctrl+click toggles its selection (on Up)
          drag_ = Drag::Nudge;
          dragNode_ = node;
          dragBand_ = kNone;
          pickDragDevices(node);  // TX.block-drag: a selected block brings the selection
          return true;
        }
        if ((e.mods & ui::mod::kShift) == 0) {
          const uint32_t sn = node < v.scene().sceneNode.size() ? v.scene().sceneNode[node] : kNone;
          if (sn == kNone || !nodeSelected(sn)) {  // select it
            if (onPage != kNone && sn != kNone) select(std::span<const uint32_t>(&sn, 1), {});
            else (void)CircuitCanvas::onPointer(e);
          }
          drag_ = Drag::MaybeMoveDevice;
          dragNode_ = node;
          pickDragDevices(node);  // TX.block-drag: the selection it is in moves with it
          dropRestKnown_ = false;
          return true;
        }
        // CD.1: Shift + drag moves the pressed block alone (whatever is selected); a Shift+click adds it to the selection (on
        // release).
        if (!(pp.nodes[node].group && pp.nodes[node].groupOpen)) {
          drag_ = Drag::MaybeMoveAlone;
          dragNode_ = node;
          dragDevices_.assign(1, pp.nodes[node].device);  // TX.block-drag: the block alone, drawn live
          dropRestKnown_ = false;
          return true;
        }
      }
      return CircuitCanvas::onPointer(e);
    }
    case ui::PointerType::Move: {
      if (drag_ == Drag::None) {
        if (!bandDrawn()) hoverCursor_ = pressCursor(e.pos);  // T4.16c: what a press here would do (cursorAt returns it)
        const bool taken = CircuitCanvas::onPointer(e);
        if (bandDrawn()) v.selectGroup({});  // BR23.A: a box drawn inside a group: its blocks, not the group
        return taken;
      }
      last_ = e.pos;
      // TX.orbit-ports: a drag out of an output port that moves along the block's edge (more than away from it) slides
      // the port instead of drawing a cable.
      if (drag_ == Drag::Wire && portMaybe_ && port_.node < pp.nodes.size()) {
        const Node& pn = pp.nodes[port_.node];
        const float off = (circuit::kOrbitPortR + circuit::kOrbitGap) * pn.scale;
        const float d = circuit::outlineDistance(pn.outline, toWorld(e.pos)) - off;
        if (std::fabs(d) * deviceScale() > kPortBandPx * us) {
          portMaybe_ = false;  // off the port's orbit: the cable it draws
        } else if (std::hypot(e.pos.x - press_.x, e.pos.y - press_.y) >= kPortSlidePx * us) {
          portMaybe_ = false;  // along the edge: the port slides
          portWire_ = true;    // (pulled away from the edge again, it is the cable after all)
          clearLooseCable();
          from_ = {};
          drag_ = Drag::Port;
        }
      }
      // A slide that began as an output's cable and is pulled well away from the edge, or (BR22.G) onto another block's
      // control or input right beside it: the cable after all (the port goes back to following its cables).
      if (drag_ == Drag::Port && portWire_ && port_.node < pp.nodes.size()) {
        const Node& pn = pp.nodes[port_.node];
        const float off = (circuit::kOrbitPortR + circuit::kOrbitGap) * pn.scale;
        if (std::fabs(circuit::outlineDistance(pn.outline, toWorld(e.pos)) - off) * deviceScale() > kPortLeavePx * us ||
            overOtherTarget(e.pos, port_.node)) {
          if (portPin_ != kNone) releasePort(portPin_);
          portWire_ = portMoved_ = false;
          from_ = port_;
          drag_ = Drag::Wire;
          wireCursor_ = ui::Cursor::Crosshair;
          hoverClash_ = doc::WireClash::None;
        }
      }
      // GU.5: a block, an output's cable or a control's (W) over a panel window: the window shows it would take it.
      v.setPanelDropHover(e.pos, drag_ == Drag::MoveDevice || drag_ == Drag::Wire || drag_ == Drag::BackWire);
      switch (drag_) {
        case Drag::Port:  // TX.orbit-ports
          if (portMoved_ || std::max(std::fabs(e.pos.x - press_.x), std::fabs(e.pos.y - press_.y)) >= drag::kClickSlop * us)
            (void)portSlide(e.pos);
          break;
        case Drag::Wire:
          // TX.free-rack: a wire from a block of the rack leaves the canvas: the host (the Device view's cable layer)
          // takes the drag over, onto the chain's knobs and inputs.
          if (v.freeRack() && v.onWireOutside && !rect().contains(e.pos) && from_.valid() && from_.node < pp.nodes.size() &&
              pp.nodes[from_.node].kind == NodeKind::Device && from_.port < pp.nodes[from_.node].outputs.size()) {
            doc::DeviceId from = pp.nodes[from_.node].device;
            std::string port = pp.nodes[from_.node].outputs[from_.port].name;
            if (const size_t at = port.rfind('@'); at != std::string::npos) {  // a closed group's (a rack's) member
              from = doc::DeviceId{static_cast<uint32_t>(std::stoul(port.substr(at + 1)))};
              port.resize(at);
            }
            endMergeEdge();
            drag_ = Drag::None;
            from_ = {};
            clearLooseCable();  // the host's cable layer draws it from here
            markDirty();
            v.onWireOutside(from, port, e.pos);
            return true;
          }
          if (const char* why = wireRefusal(e.pos); why != nullptr) {
            wireCursor_ = ui::Cursor::NotAllowed;
            // WI.3: over a target whose declared type clashes, the status line says why at once.
            doc::WireClash clash = typeClashAt(e.pos);
            if (doc::wireClashText(clash).data() != why) clash = doc::WireClash::None;
            if (clash != hoverClash_ && clash != doc::WireClash::None) v.context().setStatus(why);
            hoverClash_ = clash;
          } else {
            wireCursor_ = ui::Cursor::Crosshair;
            hoverClash_ = doc::WireClash::None;
          }
          updateMergeEdge(e.pos);  // BR.AB: over a cable, that cable shows it would take a VCA
          updateLoose(e.pos);
          markDirty();
          break;
        case Drag::MoveDevice:
          // TX.free-rack: dragged out of the rack, the host shows where the block would land (the chain).
          if (v.freeRack() && v.onBlockOutside && dragNode_ < pp.nodes.size()) {
            if (!rect().contains(e.pos)) {
              outside_ = true;
              (void)v.onBlockOutside(pp.nodes[dragNode_].device, e.pos, false);
            } else if (outside_) {
              leaveOutside(e.pos);
            }
          }
          dragToPlace(e.pos, e.mods);  // TX.block-drag: the block itself at the pointer, its cables on its ports; CD.1
          break;
        case Drag::Nudge:
          if (!liftBuilt_) v.landPush();  // TX.block-drag: a push still gliding lands first
          liftDrag();
          break;
        case Drag::Resize: {
          // The bottom-right corner follows the pointer along the block's diagonal (its top-left stays): the press-time
          // size, so the re-laid-out block under the pointer does not feed back into the drag.
          const float s = deviceScale();
          const float dx = (e.pos.x - press_.x) / s, dy = (e.pos.y - press_.y) / s;
          const float d2 = std::max(1.0f, resizeW0_ * resizeW0_ + resizeH0_ * resizeH0_);
          const float k = resizeK0_ * (1.0f + (dx * resizeW0_ + dy * resizeH0_) / d2);
          if (resizeTrack_.valid()) (void)v.setMixerScale(resizeTrack_, k);  // TL.4
          else if (v.setBlockScale(resizeDevice_, ProjectPatchView::clampBlockScale(k, (e.mods & ui::mod::kShift) != 0)) && resizeFrame_)
            (void)v.holdFrame(resizeDevice_, {resizeX0_, resizeY0_});
          markDirty();
          break;
        }
        case Drag::Stretch:  // DT.3
          stretchDrag(e.pos);
          markDirty();
          break;
        case Drag::MaybeMoveDevice:
        case Drag::MaybeMoveAlone:  // CD.1
          if (std::max(std::fabs(e.pos.x - press_.x), std::fabs(e.pos.y - press_.y)) >= drag::kClickSlop * us) {
            v.landPush();  // TX.block-drag: a push still gliding lands first (the drag moves blocks where they are)
            drag_ = Drag::MoveDevice;
            dragToPlace(e.pos, e.mods);
          }
          break;
        case Drag::MaybeMoveMixer:  // TX.mixer-look
          if (std::max(std::fabs(e.pos.x - press_.x), std::fabs(e.pos.y - press_.y)) >= drag::kClickSlop * us) {
            v.landPush();
            drag_ = Drag::MoveMixer;
            liftDrag();
          }
          break;
        case Drag::MaybeRoute:  // CB.1
          if (std::max(std::fabs(e.pos.x - press_.x), std::fabs(e.pos.y - press_.y)) < drag::kClickSlop * us) break;
          if (!beginCableRoute(routeSeg_.wire, routeSeg_.slot)) {
            drag_ = Drag::None;
            break;
          }
          drag_ = Drag::Route;
          [[fallthrough]];
        case Drag::Route: {
          const graph::Point2 w = toWorld(e.pos);
          dragCableRoute(routeSeg_.vertical ? w.x : w.y, (e.mods & ui::mod::kAlt) == 0);
          break;
        }
        case Drag::MoveMixer: liftDrag(); break;
        case Drag::BackWire:  // TX.node-menu
          updateLoose(e.pos);
          markDirty();
          break;
        case Drag::Lane:
        case Drag::LaneSize:  // TL.1: laneEdgePointer's
        case Drag::Tap:
        case Drag::LaneRuler:  // TL.4: laneRulerPointer's
        case Drag::Cut:        // bug-wire-cut: (handled first)
    case Drag::None: break;
      }
      return true;
    }
    case ui::PointerType::Up: {
      const Drag d = drag_;
      if (d == Drag::MoveDevice) updateDrop(e.pos, e.mods);  // CD.1: what is lit at the release
      drag_ = Drag::None;
      endMergeEdge();  // BR.AB: the hovered cable's highlight ends (finishWire finds the cable again)
      v.setPanelDropHover(e.pos, false);  // GU.5
      if (d == Drag::None) return CircuitCanvas::onPointer(e);
      last_ = e.pos;
      portMaybe_ = false;
      portWire_ = false;
      switch (d) {
        case Drag::Port: {  // TX.orbit-ports: pinned where it was let go (a click: nothing)
          const uint32_t pinIdx = portPin_;
          const PinHit pt = port_;
          portPin_ = kNone;
          if (pinIdx != kNone) releasePort(pinIdx);
          if (portMoved_ && pt.valid() && pt.node < pp.nodes.size() && pp.nodes[pt.node].kind == NodeKind::Device)
            (void)v.pinPort(pp.nodes[pt.node].device, pt.input, portAngle_);
          portMoved_ = false;
          break;
        }
        case Drag::Wire: {
          // GU.5: an output's cable released on a panel window: a mod source of that output there.
          if (panel::PanelWindow* pw = v.panelWindowAt(e.pos);
              pw != nullptr && from_.valid() && from_.node < pp.nodes.size() && pp.nodes[from_.node].kind == NodeKind::Device &&
              from_.port < pp.nodes[from_.node].outputs.size()) {
            const Node& a = pp.nodes[from_.node];
            doc::DeviceId dev = a.device;
            std::string port = a.outputs[from_.port].name;
            if (const size_t at = port.rfind('@'); at != std::string::npos && a.group) {
              dev = doc::DeviceId{static_cast<uint32_t>(std::stoul(port.substr(at + 1)))};
              port.resize(at);
            }
            const doc::Binding b = doc::signalBinding(dev, port);
            (void)v.dropOnPanelWindow(*pw, std::span<const doc::Binding>(&b, 1), e.pos);
            clearLooseCable();
            break;
          }
          // TX.node-menu: released with Ctrl held, a made connection keeps a new cable from the same source on the pointer.
          rememberSource();
          const doc::Snapshot before = v.context().doc();
          menuFromDrop_ = false;
          finishWire(e.pos);  // a made connection's new cable takes the loose cable's motion over (no pop)
          if ((e.mods & ui::mod::kCtrl) && v.context().doc() != before && resolveSource()) {
            sticky_ = true;
            drag_ = Drag::Wire;
            last_ = e.pos;
            dropLooseCable();
            updateLoose(e.pos);  // a new cable from the same port on the pointer
            markDirty();
            return true;
          }
          if (!menuFromDrop_) dropLooseCable();  // (the node menu's: it hangs there until the menu closes)
          break;
        }
        case Drag::BackWire:
          menuFromDrop_ = false;
          edgeGhost_ = {};
          // MX.17: a plain press on an input pin released where it was pressed: a click, no cable.
          if (backPlain_ && std::max(std::fabs(e.pos.x - press_.x), std::fabs(e.pos.y - press_.y)) < drag::kClickSlop * us) {
            clearLooseCable();
            break;
          }
          if (panel::PanelWindow* pw = v.panelWindowAt(e.pos)) {  // GU.5: a control dragged onto a panel window
            const doc::Binding b = doc::controlBinding(backDevice_, backParam_);
            (void)v.dropOnPanelWindow(*pw, std::span<const doc::Binding>(&b, 1), e.pos);
            clearLooseCable();
            break;
          }
          finishBackWire(e.pos);
          if (!menuFromDrop_) dropLooseCable();
          break;
        case Drag::MaybeMoveAlone:
          if (dragNode_ < v.scene().sceneNode.size() && v.scene().sceneNode[dragNode_] != kNone) {  // a Shift+click: add it
            const uint32_t one[1] = {v.scene().sceneNode[dragNode_]};
            select(one, {}, true);
          }
          break;
        case Drag::MoveDevice:
          // GU.5: blocks dropped on a panel window: their controls go onto that panel (the blocks stay where they were).
          if (panel::PanelWindow* pw = v.panelWindowAt(e.pos)) {
            std::vector<doc::Binding> bs;
            for (const doc::DeviceId dd : dragDevices_)
              for (doc::Binding& b : v.controlsOf(dd)) bs.push_back(std::move(b));
            (void)v.dropOnPanelWindow(*pw, bs, e.pos);
            break;
          }
          finishDeviceMove(e.pos);
          break;
        case Drag::MaybeMoveDevice: {
          // A click on a selected block selects only it.
          const uint32_t sn = dragNode_ < v.scene().sceneNode.size() ? v.scene().sceneNode[dragNode_] : kNone;
          if (sn != kNone) {
            const uint32_t one[1] = {sn};
            select(one, {});
          }
          break;
        }
        case Drag::Nudge: {
          const float s = deviceScale();
          const float dx = (e.pos.x - press_.x) / s, dy = (e.pos.y - press_.y) / s;
          const bool moved = std::max(std::fabs(e.pos.x - press_.x), std::fabs(e.pos.y - press_.y)) >= drag::kClickSlop * us;
          if (moved && dragNode_ != kNone) {
            std::vector<uint32_t> ids;  // TX.block-drag: the selection it brought
            for (const doc::DeviceId dd : dragDevices_) ids.push_back(dd.value);
            if (ids.empty()) ids.push_back(pp.nodes[dragNode_].device.value);
            v.nudge(ids, dx, dy);
          } else if (moved && dragBand_ != kNone) {
            v.nudge(pp.bands[dragBand_].track.value, dx, dy);
          } else if (dragNode_ == kNone && dragBand_ < pp.bands.size()) {  // a click on a track's header or title strip
            const doc::TrackId track = pp.bands[dragBand_].track;  // (selecting it may lay the bands out again)
            const bool folded = pp.bands[dragBand_].folded;
            const std::optional<ui::Mods> mods = headerMods_;
            if (mods) v.clickTrack(track, *mods);
            // CI.2: its header in the column folds / unfolds its band too; with Shift or Ctrl it only selects.
            if (headerClick_ && mods && (*mods & (ui::mod::kShift | ui::mod::kCtrl)) == 0) v.setBandFolded(track, !folded);
          } else if (dragNode_ != kNone) {  // Ctrl+click: toggle the block's selection
            const uint32_t sn = dragNode_ < v.scene().sceneNode.size() ? v.scene().sceneNode[dragNode_] : kNone;
            if (sn != kNone) {
              Selection s2 = selection();
              auto it = std::lower_bound(s2.nodes.begin(), s2.nodes.end(), sn);
              if (it != s2.nodes.end() && *it == sn) s2.nodes.erase(it);
              else s2.nodes.insert(it, sn);
              select(s2.nodes, s2.wires);
            }
          }
          break;
        }
        case Drag::Route: {  // CB.1: the offsets as drawn, stored (one undo step); not storable: back
          const std::vector<CableRouted> routed = endCableRoute();
          if (!v.routeCables(routed)) cancelCableRoute();
          break;
        }
        case Drag::MaybeRoute: break;  // a click on the cable: selected at the press
        case Drag::MoveMixer: finishMixerMove(e.pos); break;  // TX.mixer-look
        case Drag::MaybeMoveMixer: break;                      // a click on the mixer's frame: nothing
        case Drag::Resize: (void)v.settleOverlaps(); break;  // applied while dragging; TX.block-drag: then the rule
        case Drag::Stretch:  // DT.3: applied while dragging: one undo step, then the overlap rule as for a resize
          endStretch(true);
          (void)v.settleOverlaps();
          break;
        case Drag::Lane:
        case Drag::LaneSize:  // TL.1: laneEdgePointer's
        case Drag::Tap:
        case Drag::LaneRuler:  // TL.4: laneRulerPointer's
        case Drag::Cut:        // bug-wire-cut: (handled first)
    case Drag::None: break;
      }
      // TX.orbit-ports: the base canvas's press state ends too (a click's Down went to it to select: until its Up it
      // took the pointer's moves as a click's, and the hover — what Delete over a cable reads — stood still).
      (void)CircuitCanvas::onPointer(e);
      endLift();  // TX.block-drag: the drop's scene placed the blocks (or they are back where they were)
      dragNode_ = dragBand_ = kNone;
      from_ = {};
      if (!sticky_) laneStart_.reset();  // TL.1
      hoverCursor_ = pressCursor(e.pos);
      markDirty();
      return true;
    }
    case ui::PointerType::Leave:
      view_.updateReadout(kNone);
      hoverCursor_ = ui::Cursor::Arrow;
      if (columnHover_.valid()) {  // SW-A-06
        columnHover_ = {};
        markDirty();
      }
      return CircuitCanvas::onPointer(e);
    default: return CircuitCanvas::onPointer(e);
  }
}

const char* ProjectCanvas::wireRefusal(Vec2 pos) const {
  const ProjectPatch& pp = view_.patch();
  if (!from_.valid() || from_.node >= pp.nodes.size()) return nullptr;
  const Node& a = pp.nodes[from_.node];
  // RT.3: onto an Audio In — the document's rules (doc::AudioInSources: audio only, not itself, no loop).
  if (const uint32_t ai = audioInAt(pos); ai != kNone && !from_.input) {
    const std::optional<doc::Wire> start = audioInStart(pp, from_);
    if (!start) return "Send: drop it on its return's input";
    const doc::TrackId track = pp.bands[pp.nodes[ai].band].track;
    const std::string_view why = doc::AudioInSources(*view_.context().doc(), track, view_.context().deviceLibrary())
                                     .refusal(doc::AudioFrom::output(*start));
    return why.empty() ? nullptr : why.data();  // (its texts are literals)
  }
  // TX.patching (SPEC §15 2026-11-01 "free patching in the circuit"): any output of a device (its main output too) or a
  // note output goes onto any parameter or input of any device. TX.all-free: a track's own signal (its source's main
  // output) and any main output onto a main input or the track's mixer: the cables the main path is made of.
  if (a.kind == NodeKind::Device || a.kind == NodeKind::Terminal || isTrackSource(a)) {
    // TX.orbit-ports: an input pin's block (an orbiting port sits outside it), else the block under the pointer.
    const PinHit h = pinAt(pos);
    const uint32_t to = h.valid() && h.input ? h.node : wireDropAt(pos);
    if (to == kNone) return nullptr;  // empty canvas (or inside an opened group): the node menu
    const bool onPin = h.valid() && h.input && h.node == to && h.port < pp.nodes[to].inputs.size();
    if (const char* why = dropRefusal(from_, to, onPin, h.port)) return why;
    // WI.3: the two ends' declared types clash (a real output onto a bool input, event vs non-event).
    if (const doc::WireClash c = typeClashAt(pos); c != doc::WireClash::None) return doc::wireClashText(c).data();
    return nullptr;
  }
  if (a.kind != NodeKind::Mixer) return nullptr;
  const uint32_t to = nodeAt(pos);
  const uint32_t band = to != kNone ? pp.nodes[to].band : bandAt(pos);
  if (band == kNone) return nullptr;
  const Band& tb = pp.bands[band];
  const std::string_view port = a.outputs[from_.port].name;
  if (port == "out")
    return tb.kind == doc::TrackKind::Midi ? "Route: a track's output goes to a group, a return (its send) or the master" : nullptr;
  // A send pin goes onto its return ("s<return id>").
  const bool itsReturn = tb.kind == doc::TrackKind::Return && port.size() > 1 && port[0] == 's' &&
                         port.substr(1) == std::to_string(tb.track.value);
  return itsReturn ? nullptr : "Send: drop it on its return's input";
}

const char* ProjectCanvas::dropRefusal(const PinHit& from, uint32_t to, bool onPin, uint32_t port) const {
  const ProjectPatch& pp = view_.patch();
  if (!from.valid() || from.input || from.node >= pp.nodes.size() || to >= pp.nodes.size()) return nullptr;
  const Node& a = pp.nodes[from.node];
  if (!(a.kind == NodeKind::Device || a.kind == NodeKind::Terminal || isTrackSource(a)))
    return "Wire: a mixer's output is a route or a send (a cable starts at a block's output)";
  const Node& t = pp.nodes[to];
  if (!wireEnd(t)) return "Wire: drop it on a device's parameter or input (or a group's Out, a track's mixer)";
  onPin = onPin && port < t.inputs.size();
  const bool notes = isTrackSource(a) && isNoteSource(pp, a);  // a MIDI track's note source
  // TX.all-free-fix1: another track's mixer takes a block's output or a track's own audio (a send-like route).
  if (notes && t.kind == NodeKind::Mixer && t.band != a.band)
    return "Wire: a track's notes go into blocks (an instrument's notes, a module's input); another track's mixer takes audio";
  if (notes && t.kind == NodeKind::Mixer && from.port != 0)
    return "Wire: a mixer takes audio (a block's output); a note output goes onto a parameter";
  // The notes (output 0) onto a pin that is not a main input, or onto a block's body (it would mean its param menu).
  if (notes && from.port == 0 && t.kind != NodeKind::Mixer && (onPin ? t.inputs[port].param : !onPin))
    return "Wire: the notes go into a main input (an instrument's notes, a module's input); a parameter takes a note output (Hz, gate, velocity)";
  // An instrument's notes input takes notes: a MIDI track's source (output 0) — TX.cross-track (SPEC §15 2026-11-03
  // "tracks are not walls"): any track's, which then plays it with its voices — no audio, no other output. AR.1: or the
  // main output of a block declared Notes out; an input DECLARED Notes has the declared rule (typeClashAt).
  const bool notesFrom = a.kind == NodeKind::Device && a.declNotesOut && from.port == 0;
  if (onPin && t.inputs[port].name == "notes" && !t.declNotesIn && !(notes && from.port == 0) && !notesFrom)
    return "Wire: an instrument's notes input takes a MIDI track's notes (from a track's source)";
  return nullptr;
}

doc::WireClash ProjectCanvas::typeClashAt(Vec2 pos) const {
  const ProjectPatch& pp = view_.patch();
  // (from_: the output the cable is drawn from — still set while the release is handled, after drag_ was reset)
  if (!from_.valid() || from_.input || from_.node >= pp.nodes.size()) return doc::WireClash::None;
  const Node& a = pp.nodes[from_.node];
  if (from_.port >= a.outputs.size()) return doc::WireClash::None;
  doc::Wire w;
  if (a.kind == NodeKind::Device || a.kind == NodeKind::Terminal) {
    w.from = a.device;
    w.port = a.outputs[from_.port].name;
    if (const size_t at = w.port.rfind('@'); at != std::string::npos && a.group) {  // a closed group's member
      w.from = doc::DeviceId{static_cast<uint32_t>(std::stoul(w.port.substr(at + 1)))};
      w.port.resize(at);
    }
  } else if (isTrackSource(a)) {
    w.noteSource = pp.bands[a.band].track;
    if (from_.port != 0) w.port = a.outputs[from_.port].name;  // a note output (0: the track's own signal / notes)
  } else {
    return doc::WireClash::None;
  }
  const PinHit pin = pinAt(pos);
  if (const uint32_t to = mixerAt(pos); to != kNone) {  // (finishWire's order)
    w.mixer = pp.bands[pp.nodes[to].band].track;
  } else if (pin.valid() && pin.input && pin.node < pp.nodes.size() && pp.nodes[pin.node].kind == NodeKind::Device &&
             pp.nodes[pin.node].mainIn >= 0 && pin.port == static_cast<uint32_t>(pp.nodes[pin.node].mainIn) &&
             pp.nodes[pin.node].inputs[pin.port].name.find('@') == std::string::npos) {
    w.to = pp.nodes[pin.node].device;  // AR.1: a block's main input pin (a `notes` pin too): kMainPort
  } else {
    const ProjectPatchView::WireTarget t = view_.wireTargetAt(pos);  // the pin or control a release connects
    if (!t.device.valid()) return doc::WireClash::None;
    w.to = t.device;
    w.param = t.param;
  }
  return doc::declaredWireClash(*view_.context().doc(), w, view_.context().deviceLibrary());
}

bool ProjectCanvas::resizeHeld() const noexcept {
  const ui::UiTree* t = tree();
  if (t == nullptr || !t->keyHeld(kResizeKey)) return false;
  const ui::Widget* f = t->focus();
  return f == nullptr || !f->acceptsTextInput();  // a text field (a face's type-in) takes S as a letter
}

uint32_t ProjectCanvas::resizableAt(Vec2 pos) const {
  const uint32_t node = nodeAt(pos);
  if (node == kNone) return kNone;
  const Node& n = view_.patch().nodes[node];
  if (n.kind == NodeKind::Mixer) return node;  // TL.4: a mixer face resizes as a block
  // TX.group-resize: an opened group by its frame (its contents are hit first) scales everything in it.
  return n.kind == NodeKind::Device && !n.expanded ? node : kNone;
}

// ---- DT.3: horizontal stretch ---------------------------------------------------------------------------------------

bool ProjectCanvas::tuningWheelPress(Vec2 pos) {
  ProjectPatchView& v = view_;
  const ProjectPatch& pp = v.patch();
  const uint32_t node = nodeAt(pos);
  if (node == kNone || pp.nodes[node].kind != NodeKind::Tuning || !pp.nodes[node].expanded || pp.nodes[node].band >= pp.bands.size()) return false;
  const Face* f = stretchFace(node);  // (the node's hosted panel)
  const std::optional<ui::Rect> r = f != nullptr ? tuningFaceWheelButton(*f) : std::nullopt;
  if (!r) return false;
  const Node& n = pp.nodes[node];
  const graph::Point2 w = toWorld(pos);
  if (!(w.x >= n.x + r->x0 && w.x <= n.x + r->x1 && w.y >= n.y + r->y0 && w.y <= n.y + r->y1)) return false;
  const doc::TrackId t = pp.bands[n.band].track;
  v.setTuningWheel(t, !v.tuningWheel(t));
  return true;
}

doc::DeviceId ProjectCanvas::presetSlotAt(Vec2 pos) const {
  if (presetSlots_.empty() || !rect().contains(pos)) return {};
  const uint32_t node = nodeAt(pos);
  const ProjectPatch& pp = view_.patch();
  if (node == kNone || node >= pp.nodes.size() || !pp.nodes[node].group || !pp.nodes[node].groupOpen || pinAt(pos).valid()) return {};
  const auto it = presetSlots_.find(pp.nodes[node].device.value);
  if (it == presetSlots_.end()) return {};
  const Rect& b = it->second;
  return pos.x >= b.x0 && pos.x <= b.x1 && pos.y >= b.y0 && pos.y <= b.y1 ? pp.nodes[node].device : doc::DeviceId{};
}

uint32_t ProjectCanvas::bypassAt(Vec2 pos) const {
  if (!scene() || lod() == Lod::Far || !rect().contains(pos)) return kNone;
  if (pinAt(pos).valid()) return kNone;  // a port orbiting over the corner keeps its press (a cable, a pin drag)
  const ProjectPatchView& v = view_;
  const ProjectPatch& pp = v.patch();
  const uint32_t node = nodeAt(pos);
  if (node == kNone || node >= pp.nodes.size()) return kNone;
  const Node& n = pp.nodes[node];
  if (node < v.scene().sceneNode.size() && v.scene().sceneNode[node] == kNone && !(n.group && n.groupOpen)) return kNone;  // drawn as its atoms
  LaneRect b;
  if (!bypassShown(node, b)) return kNone;
  const graph::Point2 w = toWorld(pos);
  return w.x >= b.x0 && w.x <= b.x1 && w.y >= b.y0 && w.y <= b.y1 ? node : kNone;
}

bool ProjectCanvas::bypassShown(uint32_t node, LaneRect& out) const {
  const Node& n = view_.patch().nodes[node];
  if (!shownNode(n) || !view_.bypassButton(n, out)) return false;
  if (n.group && n.groupOpen && deviceScale() * metrics::kCapsuleTitle < 12.0f) return false;  // its strip too thin
  const Rect d = deviceRect(out.x0, out.y0, out.x1 - out.x0, out.y1 - out.y0);
  if (d.x1 - d.x0 < 8.0f) return false;  // too small to hit (far out)
  return !n.bypassHover || !n.active || bypassHover_ == node;  // a compact face: on hover (or while bypassed)
}

Face* ProjectCanvas::stretchFace(uint32_t node) const {
  const ProjectPatchView& v = view_;
  const uint32_t sn = node < v.scene().sceneNode.size() ? v.scene().sceneNode[node] : kNone;
  return sn != kNone ? panelOn(sn) : nullptr;
}

uint32_t ProjectCanvas::stretchEdgeAt(Vec2 pos, bool* left) const {
  if (!scene() || panning() || pinAt(pos).valid()) return kNone;
  const uint32_t node = nodeAt(pos);
  if (node == kNone) return kNone;
  const Node& n = view_.patch().nodes[node];
  if (n.kind != NodeKind::Device || !n.groupPanel || n.groupOpen || n.expanded) return kNone;
  const Face* f = stretchFace(node);
  if (f == nullptr || !f->stretchX()) return kNone;
  // kStretchEdgePx inside the edge, but at most 6 face units (a slider's end stays its own when zoomed out).
  const float us = tree() ? tree()->scale() : 1.0f;
  const float zone = std::min(kStretchEdgePx * us / std::max(deviceScale(), 1e-6f), 6.0f * n.scale);
  const float x = toWorld(pos).x;
  const bool l = x - n.x <= zone, r = n.x + n.w - x <= zone;
  if (!l && !r) return kNone;
  if (left != nullptr) *left = l && !(r && n.x + n.w - x < x - n.x);
  return node;
}

void ProjectCanvas::stretchDrag(Vec2 pos) {
  ProjectPatchView& v = view_;
  uint32_t node = v.patch().nodeOf(stretchDevice_);
  Face* f = node != kNone ? stretchFace(node) : nullptr;
  if (f == nullptr) return;
  const float dx = (pos.x - press_.x) / std::max(deviceScale(), 1e-6f) / stretchK_;
  // bug-spawn-resize: the other blocks keep their places (a wider block on the path or a capsule's circuit shifts the
  // slots after it); the block itself its top-left.
  const std::vector<ProjectPatchView::Place> before = v.places();
  if (!f->stretchTo(stretchW0_ + (stretchLeft_ ? -dx : dx))) return;  // (f may be gone: a new size)
  (void)v.keepPlaces(before);
  if (!stretchLeft_) return;
  // The left edge: the right one stays where it was at the press (the block moves left as it widens).
  node = v.patch().nodeOf(stretchDevice_);
  if (node == kNone) return;
  const Node& n = v.patch().nodes[node];
  v.nudge(stretchDevice_.value, stretchRight_ - n.w - n.x, 0.0f);
}

void ProjectCanvas::endStretch(bool commit) {
  ProjectPatchView& v = view_;
  doc::DocumentStore& st = v.context().store();
  const std::vector<ProjectPatchView::Place> before = v.places();
  if (st.inGesture()) (void)(commit ? st.commitGesture() : st.cancelGesture());
  if (!commit) (void)v.keepPlaces(before);  // bug-spawn-resize: back to the press's width, the others where they are
  if (!commit && stretchLeft_) {  // back where it was
    const auto& nudges = st.view().patchNudges;
    const auto it = nudges.find(stretchDevice_.value);
    const float now = it == nudges.end() ? 0.0f : it->second.dx;
    v.nudge(stretchDevice_.value, (stretchNudge0_ - now) * v.placeUnit(stretchDevice_.value), 0.0f);  // (BR.H: stored units)
  }
  drag_ = Drag::None;
  stretchDevice_ = {};
  markDirty();
}

ui::Cursor ProjectCanvas::cursorAt(Vec2 pos) const {
  if (faceDragging()) return faceCursor(pos);  // TMM.4
  // TX.resize: S held over a block (what a press would do) and the resize drag itself.
  if (drag_ == Drag::Resize || (drag_ == Drag::None && !panning() && resizeHeld() && resizableAt(pos) != kNone))
    return ui::Cursor::ResizeNWSE;
  switch (drag_) {
    case Drag::Wire: return wireCursor_;
    case Drag::MoveDevice: return bandAt(pos) == kNone && !view_.freeRack() && !drop_.valid() ? ui::Cursor::NotAllowed : ui::Cursor::Move;
    case Drag::MaybeMoveDevice:
    case Drag::Nudge: return ui::Cursor::Move;
    case Drag::MaybeMoveMixer: return ui::Cursor::Move;  // TX.mixer-look
    case Drag::MoveMixer: return bandAt(pos) == (dragNode_ < view_.patch().nodes.size() ? view_.patch().nodes[dragNode_].band : kNone)
                                     ? ui::Cursor::Move
                                     : ui::Cursor::NotAllowed;
    case Drag::Resize: return ui::Cursor::ResizeNWSE;
    case Drag::Lane: return laneCursor_;  // TX.lane-edit: the arrangement's gesture cursor
    case Drag::BackWire: return ui::Cursor::Crosshair;  // TX.node-menu
    case Drag::MaybeMoveAlone: return ui::Cursor::Move;
    case Drag::Port: return ui::Cursor::Move;  // TX.orbit-ports
    case Drag::LaneSize: return ui::Cursor::ResizeNS;  // TL.1
    case Drag::Tap: return ui::Cursor::ResizeEW;
    case Drag::LaneRuler: return ui::Cursor::ResizeNS;  // TL.4: a drag zooms (sideways: scrolls), as the ruler's
    case Drag::Stretch: return ui::Cursor::ResizeEW;  // DT.3
    case Drag::Cut: return ui::Cursor::Crosshair;     // bug-wire-cut
    case Drag::MaybeRoute:
    case Drag::Route: return routeSeg_.vertical ? ui::Cursor::ResizeEW : ui::Cursor::ResizeNS;  // CB.1
    case Drag::None: break;
  }
  // TL.1: over a lane's edges (what a press there grabs).
  if (!panning() && scene()) switch (laneEdgeAt(pos).kind) {
      case LaneEdgeHit::Kind::Bottom:
      case LaneEdgeHit::Kind::SubBottom: return ui::Cursor::ResizeNS;
      case LaneEdgeHit::Kind::Tap: return ui::Cursor::ResizeEW;
      case LaneEdgeHit::Kind::Port:
      case LaneEdgeHit::Kind::Top: return ui::Cursor::Crosshair;
      case LaneEdgeHit::Kind::None: break;
    }
  if (!panning() && scene() && laneRulerAt(pos) != kNone) return ui::Cursor::ResizeNS;  // TL.4: a lane's scrub ruler
  if (laneHover_ && !panning() && scene()) return laneCursor_;  // TX.lane-edit: over a window body (Alt: copy / curve)
  if (panning() || altHeld() || !scene()) return CircuitCanvas::cursorAt(pos);
  return hoverCursor_;
}

ui::Cursor ProjectCanvas::pressCursor(Vec2 pos) const {
  // The order of onPointer's left press (Alt and the middle button pan: the canvas's).
  if (laneTabAt(pos).valid() || spreadButtonAt(pos).valid()) return ui::Cursor::Arrow;  // SW-A-06: a lane tab, a column cell
  if (stretchEdgeAt(pos) != kNone) return ui::Cursor::ResizeEW;  // DT.3: a stretching face's edge
  if (const ui::Cursor c = faceCursor(pos); c != ui::Cursor::Inherit) return c;  // TMM.4: a face's control
  const ProjectPatch& pp = view_.patch();
  const uint32_t onPage = lanePageAt(pos);  // FD.13: a module's page stack is the module's
  const uint32_t node = onPage != kNone ? onPage : nodeAt(pos);
  if (const PinHit pin = pinAt(pos); pin.valid() && !pin.input && wireSource(pp, pp.nodes[pin.node])) return ui::Cursor::Crosshair;
  // TX.orbit-ports: an orbiting input port slides along its block's edge.
  if (const PinHit pin = pinAt(pos); pin.valid() && pin.input && portOrbits(pp.nodes[pin.node], pin.port, true)) return ui::Cursor::Move;
  // CB.1: a free segment of an orthogonal cable: the resize cursor of the axis a drag moves it along.
  if (cablesUnder(node, pos))
    if (const CableSegment sgm = cableSegmentAt(pos); sgm.free()) {
      const ProjectScene& ps = view_.scene();
      if (sgm.wire < ps.modelEdge.size() && ps.modelEdge[sgm.wire] < pp.edges.size() && pp.edges[ps.modelEdge[sgm.wire]].routable)
        return sgm.vertical ? ui::Cursor::ResizeEW : ui::Cursor::ResizeNS;
    }
  if (node == kNone) {
    if (columnBandAt(pos) != kNone) return ui::Cursor::Arrow;  // CI.2: a click unfolds
    if (const uint32_t b = bandAt(pos); b != kNone) {
      const graph::Point2 w = toWorld(pos);
      const LaneRect tr = bandTitleRect(pp.bands[b]);
      if (w.y <= tr.y1 && w.x >= tr.x0 && (!pp.bands[b].folded || w.x <= tr.x1)) return ui::Cursor::Move;
    }
    return ui::Cursor::Arrow;
  }
  if (interiorAt(node, pos)) return ui::Cursor::Arrow;  // BR23.A: a selection box
  return pp.nodes[node].kind == NodeKind::Device || pp.nodes[node].kind == NodeKind::Mixer ? ui::Cursor::Move : ui::Cursor::Arrow;
}

void ProjectCanvas::finishWire(Vec2 pos) {
  ProjectPatchView& v = view_;
  const ProjectPatch& pp = v.patch();
  if (!from_.valid()) return;
  if (const char* why = wireRefusal(pos)) {
    v.context().setStatus(why);
    return;
  }
  const Node& a = pp.nodes[from_.node];
  const Band& fromBand = pp.bands[a.band];
  // What a node spawned from this cable, or a VCA it drops on, is wired from: the output's device and port (a closed
  // group's member: "<port>@<id>"), or a track's source (output 0: its own signal, kMainPort).
  auto outputLink = [&] {
    ProjectPatchView::SpawnLink link;
    link.kind = ProjectPatchView::SpawnLink::Kind::FromOutput;
    link.port = a.outputs[from_.port].name;
    if (isTrackSource(a)) {
      link.notes = fromBand.track;
      if (from_.port == 0) link.port.clear();  // TX.all-free: the track's own signal (kMainPort)
      if (v.pendingTap_ && v.pendingTap_->track == fromBand.track) {  // TL.1: the new cable leaves the lane there
        link.tap = std::round(v.pendingTap_->x - fromBand.x0);
        v.pendingTap_.reset();
      }
    } else {
      link.device = a.device;
      if (const size_t at = link.port.rfind('@'); at != std::string::npos && a.group) {
        link.device = doc::DeviceId{static_cast<uint32_t>(std::stoul(link.port.substr(at + 1)))};
        link.port.resize(at);
      }
    }
    return link;
  };
  // BR.AB / BR.AC (bug 2026-12-10_17-36-32): an output's cable dropped on a cable (not on a jack or a block): a VCA
  // goes into that cable near the drop and the dropped cable into its In too — the two sum (ProjectPatchView::
  // insertVcaMerge; one undo step).
  if (const uint32_t ge = mergeEdgeAt(pos); ge != kNone) {
    (void)v.insertVcaMerge(ge, outputLink(), toWorld(pos));
    return;
  }
  // RT.3: onto an Audio In: that track's Audio From (one source: a cable there before is replaced, one undo step).
  if (const uint32_t ai = audioInAt(pos); ai != kNone) {
    if (std::optional<doc::Wire> w = audioInStart(pp, from_)) {
      w->recordInput = pp.bands[pp.nodes[ai].band].track;
      (void)v.connectEnds(std::move(*w));
    }
    return;
  }
  // TX.node-menu: an output's cable released on empty space: the node menu (nodes with an input first); the node arrives
  // wired from that output.
  if ((a.kind == NodeKind::Device || a.kind == NodeKind::Terminal || isTrackSource(a)) && wireDropAt(pos) == kNone && !pinAt(pos).valid() &&
      rect().contains(pos)) {
    const ProjectPatchView::SpawnLink link = outputLink();
    menuFromDrop_ = v.openSpawnMenu(pos, link) != nullptr;
    return;
  }
  // Any output of a device or (TMM.10-fix2) a note output: onto an input pin (an audio input, a wired input, a param a
  // wire drives), that port; TX.patching: onto a face's control, that param; onto a device anywhere else, a menu of its
  // params and inputs.
  if (a.kind == NodeKind::Device || a.kind == NodeKind::Terminal || isTrackSource(a)) {
    // TX.all-free: a track source's output 0 is its own signal (kMainPort); its others a MIDI track's note outputs.
    std::string port = isTrackSource(a) && from_.port == 0 ? std::string() : a.outputs[from_.port].name;
    const bool device = a.kind == NodeKind::Device || a.kind == NodeKind::Terminal;  // TX.groups: In is the group's port
    doc::DeviceId from = device ? a.device : doc::DeviceId{};
    // A group's port of a block inside it ("<port>@<id>": a closed block's, BR.patch-io an opened frame's socket): that
    // block's port.
    if (const size_t at = port.rfind('@'); device && a.group && at != std::string::npos) {
      from = doc::DeviceId{static_cast<uint32_t>(std::stoul(port.substr(at + 1)))};
      port.resize(at);
    }
    const doc::TrackId notes = device ? doc::TrackId{} : fromBand.track;
    auto wire = [&](doc::DeviceId to, const std::string& param) {
      (void)(notes.valid() ? v.connectNotes(notes, port, to, param) : v.connect(from, port, to, param));
    };
    // TX.all-free: onto the band's mixer: into its input (the track's signal at the end of its path).
    if (const uint32_t to = mixerAt(pos); to != kNone) {
      doc::Wire w;
      w.from = from;
      w.noteSource = notes;
      w.port = port;
      w.mixer = pp.bands[pp.nodes[to].band].track;
      (void)v.connectEnds(std::move(w));
      return;
    }
    const PinHit target = pinAt(pos);
    if (target.valid() && target.input && wireEnd(pp.nodes[target.node])) {
      const Node& t = pp.nodes[target.node];
      if (const Port* q = wireTarget(t, target.port)) {
        std::string param = q->name;
        // TX.all-free: an instrument's `notes` takes a track's source (the notes: TX.cross-track — any MIDI track's, which
        // then plays it with its voices; its own track's is a main link, the head of the path); a rack's input only a
        // main output (a main link). Any other output there is refused, as before.
        // AR.1: an input DECLARED Notes (a note device's) is wired by the declared rule (connectEnds refuses the rest).
        const bool notesIn = param == "notes" && !t.declNotesIn;
        const bool mainOnly = notesIn;
        const bool fromSource = isTrackSource(a) && from_.port == 0 && (a.band == t.band || (notesIn && isNoteSource(pp, a)));
        const bool fromMain = fromSource || ((!notesIn || a.declNotesOut) && a.kind == NodeKind::Device &&
                                             a.outputs[from_.port].name == v.mainPorts(a.device).out);
        if (mainOnly && !fromMain) return;
        if (mainOnly) param.clear();
        doc::DeviceId to = t.device;
        if (const size_t at = param.rfind('@'); t.group && at != std::string::npos) {  // a device inside the closed group
          to = doc::DeviceId{static_cast<uint32_t>(std::stoul(param.substr(at + 1)))};
          param.resize(at);
        }
        wire(to, param);
        return;
      }
    }
    // TX.patching: a face's control (the Phase accumulator's frequency or phase, a VCA's knob …): that param;
    if (const FaceParamHit fh = faceParamAt(pos); !fh.param.empty() && fh.node < v.scene().modelNode.size()) {
      const uint32_t mn = v.scene().modelNode[fh.node];
      // PB.7: a plugin's strip slider or plugin-face knob too (its param `p<id>`; before, such a drop opened the menu).
      if (mn < pp.nodes.size() && pp.nodes[mn].kind == NodeKind::Device &&
          (pp.nodes[mn].face != nullptr || pp.nodes[mn].editor || pp.nodes[mn].pluginFace) && v.scene().sceneNode[mn] == fh.node) {
        wire(pp.nodes[mn].device, fh.param);
        return;
      }
      // GU.5: a closed group's panel element: the control inside the group it shows (AP.9: a type panel's: its own).
      if (mn < pp.nodes.size() && pp.nodes[mn].groupPanel && v.scene().sceneNode[mn] == fh.node) {
        const doc::Binding b = panel::GroupPanelFace::controlOfKey(pp.nodes[mn].device, fh.param);
        if (b.bound()) {
          wire(b.device, b.name);
          return;
        }
      }
    }
    const uint32_t to = wireDropAt(pos);
    if (to != kNone && pp.nodes[to].kind == NodeKind::Device) (void)v.openParamMenu(from, port, to, pos, notes);
    return;
  }
  if (a.kind == NodeKind::Mixer) {
    const uint32_t to = nodeAt(pos);
    uint32_t band = to != kNone ? pp.nodes[to].band : bandAt(pos);
    if (band == kNone) return;
    const Band& tb = pp.bands[band];
    if (a.outputs[from_.port].name == "out") (void)v.routeTo(fromBand.track, tb.track);
    else (void)v.sendOn(fromBand.track, tb.track);  // a send pin onto its return (wireRefusal checked it)
  }
}

void ProjectCanvas::leaveOutside(Vec2 pos) {
  if (!outside_) return;
  outside_ = false;
  if (view_.onBlockOutside) (void)view_.onBlockOutside({}, pos, false);
}

// TX.mixer-look: a mixer dropped in its own band is placed there (its top-left moved by the drag; kept by every
// re-layout until Reset Layout or its menu's Mixer to Top Right); dropped elsewhere it goes back (a mixer is its
// track's: it does not move to another band).
void ProjectCanvas::finishMixerMove(Vec2 pos) {
  ProjectPatchView& v = view_;
  const ProjectPatch& pp = v.patch();
  if (dragNode_ >= pp.nodes.size() || pp.nodes[dragNode_].kind != NodeKind::Mixer) return;
  const Node& mx = pp.nodes[dragNode_];
  if (bandAt(pos) != mx.band) {
    v.context().setStatus("A mixer stays in its track's band: drop it there");
    return;
  }
  const graph::Point2 w = toWorld(pos), start = toWorld(press_);
  (void)v.placeMixer(pp.bands[mx.band].track, {mx.x + w.x - start.x, mx.y + w.y - start.y});
}

void ProjectCanvas::finishDeviceMove(Vec2 pos) {
  ProjectPatchView& v = view_;
  const ProjectPatch& pp = v.patch();
  if (dragNode_ == kNone) return;
  if (const SeriesDrop drop = drop_; drop.valid()) {  // CD.1: into the path where it is lit
    setDrop({});
    const graph::Point2 w = toWorld(pos), start = toWorld(press_);
    const std::vector<doc::DeviceId> moved = dragDevices_;
    (void)v.placeInSeries(moved, drop.at, w.x - start.x, w.y - start.y);
    return;
  }
  // TX.block-drag: a selection of blocks moves together — by the drag in its own band(s) (the free rack: inside it), or
  // all to the band it is dropped on (one undo step), each where it was dropped.
  if (dragDevices_.size() > 1) {
    const graph::Point2 w = toWorld(pos), start = toWorld(press_);
    const float dx = w.x - start.x, dy = w.y - start.y;
    std::vector<uint32_t> ids;
    for (const doc::DeviceId d : dragDevices_) ids.push_back(d.value);
    if (v.freeRack()) {
      if (rect().contains(pos)) v.nudge(ids, dx, dy);
      leaveOutside(pos);
      return;
    }
    const uint32_t b = bandAt(pos);
    if (b == kNone) return;
    const doc::Track* now = doc::findDevice(*v.context().doc(), pp.nodes[dragNode_].device).track;
    if (now != nullptr && now->id == pp.bands[b].track) {
      // BR.H: dropped into an opened group of the band (one none of them holds or is) that not all of them are in
      // already: they join it, shrunk to fit; else they move where they were dropped.
      uint32_t into = kNone;
      for (uint32_t i = 0; i < pp.nodes.size(); ++i) {
        const Node& c = pp.nodes[i];
        if (!c.group || !c.groupOpen || c.band != b || w.x < c.x || w.x > c.x + c.w || w.y < c.y || w.y > c.y + c.h) continue;
        bool ours = false;
        for (const doc::DeviceId d : dragDevices_)
          if (const uint32_t dn = pp.nodeOf(d); dn != kNone && (dn == i || insideNode(pp, i, dn))) ours = true;
        if (!ours) into = i;
      }
      // MX.11: blocks moved together inside the circuit area they are in stay in it (a nudge).
      if (const uint32_t a = areaAt(w, dragNode_); a != kNone && pp.nodes[a].band == b && (into == kNone || a > into)) into = a;
      const bool allIn = into != kNone && std::all_of(dragDevices_.begin(), dragDevices_.end(), [&](doc::DeviceId d) {
                           const uint32_t dn = pp.nodeOf(d);
                           return dn != kNone && pp.nodes[dn].capsule == into;
                         });
      if (into != kNone && !allIn && !pp.nodes[into].circuit) {
        (void)v.moveIntoGroup(dragDevices_, pp.nodes[into].device, dx, dy);
        return;
      }
      v.nudge(ids, dx, dy);
      return;
    }
    std::vector<graph::Point2> at;
    for (const doc::DeviceId d : dragDevices_) {
      const uint32_t n = pp.nodeOf(d);
      at.push_back(n == kNone ? w : graph::Point2{pp.nodes[n].x + pp.nodes[n].w * 0.5f + dx, pp.nodes[n].y + pp.nodes[n].h * 0.5f + dy});
    }
    (void)v.moveToTrack(dragDevices_, pp.bands[b].track, at);
    return;
  }
  // TX.free-rack: released outside the rack: the host's (into the chain); inside, the block moves where it is dropped
  // (or joins the opened capsule it is dropped into, or leaves its own).
  if (v.freeRack()) {
    const doc::DeviceId device = pp.nodes[dragNode_].device;
    if (!rect().contains(pos)) {
      outside_ = false;
      if (v.onBlockOutside) (void)v.onBlockOutside(device, pos, true);
      return;
    }
    leaveOutside(pos);
    const Node& moved = pp.nodes[dragNode_];
    const graph::Point2 w = toWorld(pos), start = toWorld(press_);
    // GU.2: the innermost opened capsule under the drop (nested capsules come after their parent), never the dragged
    // block itself or a capsule inside it.
    uint32_t into = kNone;
    for (uint32_t i = 0; i < pp.nodes.size(); ++i) {
      const Node& c = pp.nodes[i];
      if (i != dragNode_ && !insideNode(pp, i, dragNode_) && c.group && c.groupOpen && w.x >= c.x && w.x <= c.x + c.w &&
          w.y >= c.y && w.y <= c.y + c.h)
        into = i;
    }
    if (const uint32_t a = areaAt(w, dragNode_); a != kNone && (into == kNone || a > into)) into = a;  // MX.11
    if (into != kNone && into != moved.capsule && pp.nodes[into].circuit) {  // MX.11: into a circuit area
      const graph::Point2 at{moved.x + moved.w * 0.5f + w.x - start.x, moved.y + moved.h * 0.5f + w.y - start.y};
      (void)v.regroupAt(device, pp.nodes[into].device, at);
      return;
    }
    if (into != kNone && into != moved.capsule) {  // BR.H: into a group: where it was dropped, fitted
      const doc::DeviceId one[] = {device};
      (void)v.moveIntoGroup(one, pp.nodes[into].device, w.x - start.x, w.y - start.y);
      return;
    }
    if (moved.capsule != kNone && into == kNone) {  // out of its group: where it was dropped
      const graph::Point2 at{moved.x + moved.w * 0.5f + w.x - start.x, moved.y + moved.h * 0.5f + w.y - start.y};
      (void)v.regroupAt(device, {}, at);
      return;
    }
    v.nudge(device.value, w.x - start.x, w.y - start.y);
    return;
  }
  const uint32_t b = bandAt(pos);
  if (b == kNone) return;
  const Band& band = pp.bands[b];
  const Node& moved = pp.nodes[dragNode_];
  const doc::DeviceId device = moved.device;  // (AQ.7: an edit rebuilds the patch: `moved` is gone after it)
  const graph::Point2 w = toWorld(pos);
  if (pp.scoped && !pp.rooted && moved.group) return;  // TX.groups: a group panel holds the group itself still
  const doc::Track* now = doc::findDevice(*v.context().doc(), moved.device).track;
  const graph::Point2 start = toWorld(press_);
  // TX.groups: inside a capsule a block moves freely (a nudge); dragged out of it, it leaves the group; a block dropped
  // into another opened capsule of its band joins that group (from the main path: it leaves the path, joined there).
  {
    // GU.2: the innermost opened capsule under the drop, never the dragged block or a capsule inside it; a group joins
    // a capsule as any block does (groups nest).
    auto under = [&](const Node& c) { return w.x >= c.x && w.x <= c.x + c.w && w.y >= c.y && w.y <= c.y + c.h; };
    uint32_t into = kNone;
    for (uint32_t i = 0; i < pp.nodes.size(); ++i)
      if (i != dragNode_ && !insideNode(pp, i, dragNode_) && pp.nodes[i].group && pp.nodes[i].groupOpen &&
          pp.nodes[i].band == b && under(pp.nodes[i]))
        into = i;
    // MX.11: a circuit area (editable) under the drop holds it as a capsule does (an area inside a capsule: the area).
    if (const uint32_t a = areaAt(w, dragNode_); a != kNone && pp.nodes[a].band == b && (into == kNone || a > into)) into = a;
    if (moved.capsule != kNone && into == moved.capsule) {
      v.nudge(moved.device.value, w.x - start.x, w.y - start.y);
      return;
    }
    if (into != kNone && pp.nodes[into].circuit && now != nullptr && now->id == band.track) {  // MX.11: into another area
      const graph::Point2 at{moved.x + moved.w * 0.5f + w.x - start.x, moved.y + moved.h * 0.5f + w.y - start.y};
      (void)v.regroupAt(device, pp.nodes[into].device, at);
      return;
    }
    if (into != kNone && now != nullptr && now->id == band.track) {  // BR.H: where it was dropped, fitted
      const doc::DeviceId one[] = {moved.device};
      (void)v.moveIntoGroup(one, pp.nodes[into].device, w.x - start.x, w.y - start.y);
      return;
    }
    if (moved.capsule != kNone) {  // out of its group: where it was dropped
      const graph::Point2 at{moved.x + moved.w * 0.5f + w.x - start.x, moved.y + moved.h * 0.5f + w.y - start.y};
      if (now != nullptr && now->id == band.track)
        (void)v.regroupAt(device, {}, at);
      else
        (void)v.moveToTrack(device, band.track, at);  // AQ.13: onto another track (it did nothing)
      return;
    }
  }
  // TX.all-free (SPEC §15 2026-11-03 "everything is free"): in its own band a block moves where it is dropped (a nudge;
  // its cables are its place in the signal path, nothing is locked into a row); onto another band it moves to that
  // track, off its path there (its old path joined where it was), where it was dropped.
  if (now != nullptr && now->id == band.track) {
    v.nudge(moved.device.value, w.x - start.x, w.y - start.y);
    return;
  }
  (void)v.moveToTrack(moved.device, band.track, w);
}

bool ProjectCanvas::holdsMoves() const noexcept {
  return drag_ == Drag::Lane ? view_.laneHoldsMoves() : CircuitCanvas::holdsMoves();
}

// TX.lane-edit: a press in a window body goes to the arrangement's automation and editor (lane_edit.cpp: the surface
// bound for the call); its drag keeps the pointer (Drag::Lane) until it ends. Over a body (no drag) the hover shows what a
// press would grab, and laneCursor_ is its cursor. A double-click on a clip opens its editor (the piano roll, Clip View).
bool ProjectCanvas::lanePointer(const ui::PointerEvent& e) {
  ProjectPatchView& v = view_;
  if (drag_ == Drag::Lane) {
    if (e.type == ui::PointerType::Wheel) return false;
    (void)v.lanePointer(e);
    if (e.type == ui::PointerType::Move || e.type == ui::PointerType::Up) laneCursor_ = v.laneCursor(e.pos, e.mods);
    if (!v.laneDragging()) {
      drag_ = Drag::None;
      laneHover_ = v.laneEditAt(e.pos);
      if (laneHover_) v.laneHover(e.pos, e.mods);
    }
    return true;
  }
  switch (e.type) {
    case ui::PointerType::Down: {
      if (drag_ != Drag::None || (e.button != ui::PointerButton::Left && e.button != ui::PointerButton::Right) ||
          !v.laneEditAt(e.pos)) {
        if (e.button == ui::PointerButton::Left || e.button == ui::PointerButton::Right) laneFocus_ = false;
        // BR.ui: a lane without a clip row (a group's, a return's, the master's) is a time strip too: a plain press there
        // moves where play starts (the canvas goes on with the press: a drag still selects / pans as before).
        if (drag_ == Drag::None && e.button == ui::PointerButton::Left && e.clickCount == 1 &&
            (e.mods & (ui::mod::kCtrl | ui::mod::kShift | ui::mod::kAlt)) == 0 && v.laneAt(e.pos) != kNone)
          v.placeStartAt(e.pos.x);
        return false;
      }
      if (tree()) tree()->setFocus(this);
      laneFocus_ = true;
      clearSelection();  // one selection at a time: the window's (Delete, Ctrl+D … act on the clips)
      v.selectGroup({});
      if (e.button == ui::PointerButton::Left && e.clickCount >= 2 && (e.mods & (ui::mod::kCtrl | ui::mod::kShift)) == 0)
        if (const doc::ClipRef ref = v.laneClipAt(e.pos); ref.clip.valid()) {
          v.openClip(ref);
          return true;
        }
      laneHover_ = false;
      v.clearLaneHover();
      (void)v.lanePointer(e);
      if (v.laneDragging()) {
        drag_ = Drag::Lane;
        laneCursor_ = v.laneCursor(e.pos, e.mods);
      }
      return true;
    }
    case ui::PointerType::Move: {
      if (drag_ != Drag::None) return false;
      if (!panning() && v.laneEditAt(e.pos)) {
        v.laneHover(e.pos, e.mods);
        laneCursor_ = v.laneCursor(e.pos, e.mods);
        laneHover_ = true;
      } else if (laneHover_) {
        v.clearLaneHover();
        laneHover_ = false;
      }
      return false;  // the canvas's own hover (readouts, info) goes on
    }
    case ui::PointerType::Leave:
      if (laneHover_) {
        v.clearLaneHover();
        laneHover_ = false;
      }
      return false;
    default: return false;
  }
}

bool ProjectCanvas::onKeyAtPointer(const ui::KeyEvent& e) {
  if (e.key != ui::key::kTab || (e.mods & ui::mod::kChordMask) != ui::mod::kNone) return false;
  tree()->setFocus(this);
  pointer_ = tree()->pointerPos();
  return onKey(e);
}

bool ProjectCanvas::onKey(const ui::KeyEvent& e) {
  if (drag_ == Drag::MoveDevice && tree() != nullptr) updateDrop(last_, tree()->mods());  // CD.1: Ctrl pressed or released, the pointer still
  // SV.1b: in MIDI Map mode Delete removes the picked control's mapping, never a block, a note or a face's node.
  if (ViewContext& c = view_.context(); e.down && c.midiMapMode() && c.midiMapTarget() && !view_.embedded() &&
                                        (e.mods & ui::mod::kChordMask) == ui::mod::kNone &&
                                        (e.key == ui::key::kDelete || e.key == ui::key::kBackspace)) {
    (void)c.removePickedMapping();
    return true;
  }
  if (faceKey(e)) return true;  // TMM.7: the focused face first (a keyframe's Delete before the selection's)
  if (!e.down) return false;
  const ui::Mods mods = e.mods & ui::mod::kChordMask;
  if (e.key == ui::key::kEscape && drag_ == Drag::Lane) {  // TX.lane-edit: the window's drag ends without an edit
    view_.laneAbort();
    drag_ = Drag::None;
    markDirty();
    return true;
  }
  if (e.key == ui::key::kEscape && (drag_ != Drag::None || faceDragging())) {  // TMM.4: a face's drag too
    onInteractionCancelled();
    return true;
  }
  // bug-wire-cut: while a cut's halves hang, no other edit joins its gesture (Delete, the Ctrl chords); Esc ends it.
  if (drag_ == Drag::Cut && (e.key == ui::key::kDelete || e.key == ui::key::kBackspace || (mods & ui::mod::kCtrl))) {
    view_.context().setStatus("Cut: plug the halves in, click empty canvas to let go, or Esc to put the cable back");
    return true;
  }
  // TX.lane-edit: after a press in a window, the arrangement's edit chords act there (Ctrl+Shift+M, Delete, Ctrl+D …).
  if (laneFocus_ && view_.laneKey(e)) return true;
  // TX.node-menu: Esc drops a held cable; Tab opens the node menu at the pointer (over a cable: insert there); Z over a
  // cable inserts a VCA at 1.
  if (e.key == ui::key::kEscape && sticky_) {
    endMergeEdge();  // BR.AB
    sticky_ = false;
    drag_ = Drag::None;
    from_ = {};
    clearLooseCable();
    markDirty();
    return true;
  }
  // bug-wire-cut: X over a cable cuts it (its halves on the pointer).
  if (drag_ == Drag::None && !sticky_ && mods == ui::mod::kNone && e.key == kCutKey && rect().contains(pointer_))
    if (const uint32_t edge = edgeAt(pointer_); edge != kNone) {
      (void)startCut(edge, pointer_);
      return true;
    }
  if (drag_ == Drag::None && mods == ui::mod::kNone && (e.key == ui::key::kTab || e.key == 'z')) {
    Vec2 at = pointer_;
    if (!rect().contains(at)) at = {static_cast<float>(rect().x + rect().w / 2), static_cast<float>(rect().y + rect().h / 2)};
    // BR.AF: over a sample slot (a drum pad, a Sampler's well) Tab opens the sample picker into that slot.
    if (e.key == ui::key::kTab && view_.openSamplePickerAt(at) != nullptr) return true;
    uint32_t edge = edgeAt(at);
    // TX.node-menu-fix1: over a cable nothing can be inserted into (routes, sends), Tab adds a node as on empty canvas
    // (it did nothing but a status line). AR.1: a NOTES cable takes a note effect (the insert menu offers the entries
    // whose main input and output are Notes).
    if (e.key == ui::key::kTab && edge != kNone && !cuttableEdge(edge) &&
        !(view_.patch().edges[edge].kind == EdgeKind::Notes && view_.patch().edges[edge].wire.valid()))
      edge = kNone;
    if (e.key == 'z') {
      // bug-wire-cut: over an input port (a pin, a control, a mixer's input) with cables into it, one VCA takes them all
      // (the port before a cable that passes over it); over a port without cables, nothing.
      const ProjectPatch& pp = view_.patch();
      uint32_t node = kNone, port = 0;
      if (const PinHit pin = pinAt(at); pin.valid() && pin.input) {
        node = pin.node;
        port = pin.port;
      } else if (const FaceParamHit fh = faceParamAt(at); !fh.param.empty() && fh.node < view_.scene().modelNode.size()) {
        const uint32_t mn = view_.scene().modelNode[fh.node];
        if (mn < pp.nodes.size()) {
          int32_t k = pp.nodes[mn].input(fh.param);
          if (k < 0 && pp.nodes[mn].groupPanel)  // GU.5: a closed group's panel element: the control inside it
            if (const doc::Binding b = panel::GroupPanelFace::controlOfKey(pp.nodes[mn].device, fh.param); b.bound())
              k = pp.nodes[mn].input(b.name + "@" + std::to_string(b.device.value));
          if (k >= 0) node = mn, port = static_cast<uint32_t>(k);
        }
      }
      const bool cabled = node != kNone && !view_.cablesInto(node, port).empty();
      if (cabled) {
        (void)view_.insertVcaAtPort(node, port);
        return true;
      }
      if (edge != kNone) {
        (void)view_.insertVca(edge, toWorld(at));  // bug-spawn-resize: at the pointer
        return true;
      }
      if (node != kNone) {
        const Port& q = pp.nodes[node].inputs[port];
        view_.context().setStatus("Z: no cable goes into " + (q.label.empty() ? q.name : q.label) +
                                  " (Z over a cable, or over a port with cables, inserts a VCA)");
        return true;
      }
      return CircuitCanvas::onKey(e);
    }
    if (edge != kNone) (void)view_.openInsertMenu(edge, at);
    else {
      ProjectPatchView::SpawnLink link;
      link.loose = !rect().contains(tree()->pointerPos());  // CD.1 (pointer_: the last point it was over the canvas at)
      (void)view_.openSpawnMenu(at, link);
    }
    return true;
  }
  // TMM.13-fix2 (MM review M5): an embedded canvas (a group's panel, the free rack) reports these handled only when
  // they did something, so the Device view around it still gets Delete, Ctrl+G and Ctrl+Shift+G. The main view keeps
  // them (a Delete there must never fall through to the arrangement's selection behind it).
  const bool swallow = !view_.embedded();
  // BR21.D: Ctrl+Delete deletes the selection plainly (the blocks' cables go with them); Delete (below) heals.
  if (mods == ui::mod::kCtrl && (e.key == ui::key::kDelete || e.key == ui::key::kBackspace))
    return view_.deleteSelection(false) || swallow;
  // TX.orbit-ports (SPEC §15 2026-11-03): Delete with the pointer on a cable deletes that cable, selected or not (the
  // hover wins over the selection).
  // CX.1: Ctrl+X does what Delete does (the cable under the pointer, else the selection healed) and keeps the blocks for
  // Ctrl+V.
  const bool cut = mods == ui::mod::kCtrl && e.key == 'x';
  if (cut && drag_ != Drag::None) return true;
  if ((cut || (mods == ui::mod::kNone && drag_ == Drag::None && (e.key == ui::key::kDelete || e.key == ui::key::kBackspace))) &&
      hovered().kind == circuit::CanvasHit::Kind::Wire && rect().contains(pointer_))
    if (const uint32_t edge = edgeAt(pointer_); edge != kNone && view_.deleteCable(edge)) return true;
  if (cut) return view_.cutSelection() || swallow;
  if (mods == ui::mod::kNone && (e.key == ui::key::kDelete || e.key == ui::key::kBackspace)) {
    if (view_.deleteSelection(true)) return true;  // BR21.D: healed (each block's main sources joined to its targets)
    // MX.18: Backspace with nothing to delete: one container out (from inside a circuit area to the one around it).
    if (e.key == ui::key::kBackspace && drag_ == Drag::None && view_.leaveInterior()) return true;
    return swallow;
  }

  // TX.groups: Ctrl+G groups the selection, Ctrl+Shift+G ungroups (before the keymap: the Device view's Ctrl+G makes a
  // rack there).
  // GL.5: Ctrl+C / Ctrl+V / Ctrl+Shift+V with the pointer on a groove block: its track's groove copied, linked, pasted as
  // an independent copy (ProjectPatchView::copyGroove / pasteGroove).
  if ((e.key == 'c' && mods == ui::mod::kCtrl) || (e.key == 'v' && (mods == ui::mod::kCtrl || mods == (ui::mod::kCtrl | ui::mod::kShift))))
    if (rect().contains(pointer_)) {
      const ProjectPatch& pp = view_.patch();
      const uint32_t node = nodeAt(pointer_);
      if (node != kNone && pp.nodes[node].kind == NodeKind::Groove && pp.nodes[node].band < pp.bands.size()) {
        const doc::TrackId t = pp.bands[pp.nodes[node].band].track;
        return (e.key == 'c' ? view_.copyGroove(t) : view_.pasteGroove(t, (mods & ui::mod::kShift) != 0)) || swallow;
      }
    }
  // GU.2: Ctrl+C copies the selected blocks with the wires among them, Ctrl+V pastes a fresh copy at the pointer.
  if (e.key == 'c' && mods == ui::mod::kCtrl) return view_.copySelection() || swallow;
  if (e.key == 'v' && mods == ui::mod::kCtrl) {
    Vec2 at = pointer_;
    if (!rect().contains(at)) at = {static_cast<float>(rect().x + rect().w / 2), static_cast<float>(rect().y + rect().h / 2)};
    return view_.pasteAt(toWorld(at), !rect().contains(tree()->pointerPos())) || swallow;
  }
  // DU.1: Ctrl+D duplicates the selected blocks beside them (an embedded canvas with nothing selected leaves it to the
  // Device view around it).
  if (e.key == 'd' && mods == ui::mod::kCtrl) return view_.duplicateSelection() || swallow;
  if (e.key == 'r' && mods == ui::mod::kCtrl) return view_.renameSelection() || swallow;  // SV.1b
  if (e.key == 'g' && mods == ui::mod::kCtrl) return view_.groupSelection() || swallow;
  // GU.5: P sends the selected control (or the selected blocks' controls) to its group's panel.
  if (e.key == 'p' && mods == ui::mod::kNone && !view_.embedded()) return view_.sendSelectionToPanel() || swallow;
  if (e.key == 'g' && mods == (ui::mod::kCtrl | ui::mod::kShift)) return view_.ungroupSelection() || swallow;
  if (mods == ui::mod::kNone && e.key == '0' && !ui::isKeypad(e)) {
    const std::vector<doc::DeviceId> d = view_.selectedDevices();
    return (!d.empty() && view_.toggleDevicesActive(d)) || swallow;
  }
  if (mods == ui::mod::kNone && e.key == 'f') {
    view_.fitAll();
    return true;
  }
  // FD.12: Esc leaves the spread tool first, then the lane page.
  if (const std::optional<ViewContext::LaneSpreadTool> t = view_.context().laneSpreadTool();
      mods == ui::mod::kNone && e.key == ui::key::kEscape && t && t->on) {
    view_.toggleSpreadTool(t->module);
    return true;
  }
  if (mods == ui::mod::kNone && e.key == ui::key::kEscape && view_.context().laneTab()) {  // FD.10: back to All first
    view_.context().setLaneTab(std::nullopt);
    return true;
  }
  if (mods == ui::mod::kNone && e.key == ui::key::kEscape && view_.automationWireSource()) {  // TL.3: the wire goes first
    view_.clearAutomationWire();
    if (selection().nodes.empty() && selection().wires.empty()) return true;
  }
  if (mods == ui::mod::kNone && e.key == ui::key::kEscape && selection().nodes.empty() && selection().wires.empty()) {
    view_.fitAll();  // Esc with nothing selected: back to the whole project (semantic zoom out)
    return true;
  }
  return CircuitCanvas::onKey(e);
}

// TX.block-drag: the blocks a press drags — the pressed one, or, when it is selected, every selected block (a member of an
// opened capsule whose capsule is selected too moves with the capsule, not twice).
void ProjectCanvas::pickDragDevices(uint32_t pressed) {
  dragDevices_.clear();
  const ProjectPatch& pp = view_.patch();
  const ProjectScene& ps = view_.scene();
  if (pressed >= pp.nodes.size() || pp.nodes[pressed].kind != NodeKind::Device) return;
  const doc::DeviceId d = pp.nodes[pressed].device;
  dragDevices_.push_back(d);
  const uint32_t sn = pressed < ps.sceneNode.size() ? ps.sceneNode[pressed] : kNone;
  if (sn == kNone || !nodeSelected(sn)) return;
  std::vector<doc::DeviceId> sel = view_.selectedDevices();
  auto inSel = [&](uint32_t node) {
    return node < pp.nodes.size() && std::find(sel.begin(), sel.end(), pp.nodes[node].device) != sel.end();
  };
  for (const doc::DeviceId o : sel) {
    if (o == d) continue;
    const uint32_t n = pp.nodeOf(o);
    if (n == kNone) continue;
    bool inside = false;  // in a selected capsule (or one of its own capsules)
    for (uint32_t c = pp.nodes[n].capsule, guard = 0; c != kNone && c < pp.nodes.size() && guard < 16; c = pp.nodes[c].capsule, ++guard)
      inside = inside || inSel(c);
    if (!inside) dragDevices_.push_back(o);
  }
}

void ProjectCanvas::buildLift() {
  const ProjectPatch& pp = view_.patch();
  const ProjectScene& ps = view_.scene();
  liftModel_.assign(pp.nodes.size(), 0);
  if (dragNode_ == kNone && dragBand_ != kNone) {  // a band by its title: all of its nodes
    for (uint32_t i = 0; i < pp.nodes.size(); ++i)
      if (pp.nodes[i].band == dragBand_) liftModel_[i] = 1;
  } else {
    for (const doc::DeviceId d : dragDevices_)
      if (const uint32_t n = pp.nodeOf(d); n != kNone) liftModel_[n] = 1;
    if (dragDevices_.empty() && dragNode_ < pp.nodes.size()) liftModel_[dragNode_] = 1;
  }
  if (columnDx_ != 0.0f && dragNode_ == kNone && dragBand_ < pp.bands.size())  // CI.2: its mixer stays in the column (updateGrow)
    for (const uint32_t n : {pp.bands[dragBand_].mixer, pp.bands[dragBand_].output})
      if (n != kNone) liftModel_[n] = 0;
  // An opened capsule's contents (its terminals, its members, their own capsules') with it.
  for (bool grew = true; grew;) {
    grew = false;
    for (uint32_t i = 0; i < pp.nodes.size(); ++i) {
      const uint32_t c = pp.nodes[i].capsule;
      if (liftModel_[i] == 0 && c < pp.nodes.size() && liftModel_[c] != 0) liftModel_[i] = 1, grew = true;
    }
  }
  liftScene_.clear();
  for (uint32_t v = 0; v < ps.modelNode.size(); ++v)
    if (ps.modelNode[v] < liftModel_.size() && liftModel_[ps.modelNode[v]] != 0) liftScene_.push_back(v);
  liftBuilt_ = true;
}

void ProjectCanvas::liftDrag() {
  if (!liftBuilt_) buildLift();
  const float s = std::max(deviceScale(), 1e-6f);
  setNodeDrag(liftScene_, {(last_.x - press_.x) / s, (last_.y - press_.y) / s});
  updateGrow();  // TX.drag-grow
  markDirty();
}

void ProjectCanvas::endLift() {
  liftBuilt_ = false;
  liftModel_.clear();
  liftScene_.clear();
  dragDevices_.clear();
  clearGrow();
  clearNodeDrag();
  updateColumn(true);  // CI.2
}

// ---- TX.drag-grow: the band and the capsules a drag is in grow live (project_patch_view.h "TX.drag-grow") -----------

void ProjectCanvas::clearGrow() {
  growing_ = false;
  shiftScene_.clear();
  shiftLayers_.clear();
  shiftOffsets_.clear();
}

ProjectCanvas::WorldRect ProjectCanvas::bandNow(uint32_t band) const noexcept {
  const ProjectPatch& pp = view_.patch();
  if (band >= pp.bands.size()) return {};
  if (growing_ && band < growBand_.size()) return growBand_[band];
  const Band& b = pp.bands[band];
  return {b.x0, b.y, b.x1, b.y + b.h};
}

ProjectCanvas::WorldRect ProjectCanvas::containerNow(uint32_t band) const noexcept {
  const ProjectPatch& pp = view_.patch();
  if (band >= pp.bands.size()) return {};
  if (growing_ && band < growCont_.size()) return growCont_[band];
  const Band& b = pp.bands[band];
  return {b.cx0, b.cy0, b.cx1, b.cy1};
}

ProjectCanvas::WorldRect ProjectCanvas::frameNow(uint32_t node) const noexcept {
  const ProjectPatch& pp = view_.patch();
  if (node >= pp.nodes.size()) return {};
  const Node& n = pp.nodes[node];
  if (growing_ && n.group && n.groupOpen && node < growFrame_.size()) return growFrame_[node];
  return {n.x, n.y, n.x + n.w, n.y + n.h};
}

void ProjectCanvas::updateGrow() {
  ProjectPatchView& v = view_;
  const ProjectPatch& pp = v.patch();
  const ProjectScene& ps = v.scene();
  const size_t nn = pp.nodes.size(), nb = pp.bands.size();
  for (uint8_t& k : liftModel_)
    if (k > 1) k = 0;
  growing_ = false;
  shiftScene_.clear();
  shiftLayers_.clear();
  shiftOffsets_.clear();
  auto finish = [&] {
    if (!growing_ && liftModel_.size() == nn) shiftColumnNodes();  // CI.2
    setNodeShift(shiftScene_, shiftLayers_, shiftOffsets_);
  };
  if (!liftBuilt_ || dragNode_ >= nn || liftModel_.size() != nn) return finish();
  // Where the drop will put the dragged blocks: finishDeviceMove's / finishMixerMove's / a nudge's rule, on the model as
  // laid out (so the growth never feeds back into it).
  enum class Plan : uint8_t { None, InPlace, Into, Band };
  Plan plan = Plan::None;
  uint32_t into = kNone, toBand = kNone;
  const Node& moved = pp.nodes[dragNode_];
  const uint32_t under = bandAt(last_);
  switch (drag_) {
    case Drag::Nudge: plan = Plan::InPlace; break;
    case Drag::MoveMixer: plan = moved.kind == NodeKind::Mixer && under == moved.band ? Plan::InPlace : Plan::None; break;
    case Drag::MoveDevice: {
      if (v.panelWindowAt(last_) != nullptr) break;  // GU.5: its controls go onto the panel; the blocks stay
      if (drop_.node != kNone) break;                // CD.1: beside a block: not where the drag has them
      const graph::Point2 w = toWorld(last_);
      auto openUnder = [&](uint32_t band) {  // the innermost opened capsule under the pointer (not the block or in it)
        uint32_t found = kNone;
        for (uint32_t i = 0; i < nn; ++i) {
          const Node& c = pp.nodes[i];
          if (i != dragNode_ && c.group && c.groupOpen && (band == kNone || c.band == band) && w.x >= c.x && w.x <= c.x + c.w &&
              w.y >= c.y && w.y <= c.y + c.h && !insideNode(pp, i, dragNode_))
            found = i;
        }
        // MX.11: an editable circuit area holds a drop as a capsule does (finishDeviceMove)
        if (const uint32_t a = areaAt(w, dragNode_); a != kNone && (band == kNone || pp.nodes[a].band == band) && (found == kNone || a > found))
          found = a;
        return found;
      };
      if (v.freeRack()) {
        if (!rect().contains(last_)) break;
        toBand = moved.band;
        if (dragDevices_.size() > 1) {
          plan = Plan::InPlace;
          break;
        }
        into = openUnder(kNone);
        const bool regroup = moved.capsule != kNone ? into != moved.capsule : into != kNone;
        plan = !regroup ? Plan::InPlace : into != kNone ? Plan::Into : Plan::Band;
        break;
      }
      if (under == kNone) break;
      toBand = under;
      if (dragDevices_.size() > 1) {
        plan = under == moved.band ? Plan::InPlace : Plan::Band;
        break;
      }
      if (pp.scoped && !pp.rooted && moved.group) break;
      into = openUnder(under);
      if (moved.capsule != kNone) {
        if (into == moved.capsule) plan = Plan::InPlace;
        else if (under == moved.band) plan = into != kNone ? Plan::Into : Plan::Band;
      } else if (into != kNone && under == moved.band) {
        plan = Plan::Into;
      } else {
        plan = under == moved.band ? Plan::InPlace : Plan::Band;
      }
      break;
    }
    default: break;  // a band by its title: nothing grows
  }
  if (plan == Plan::None) return finish();
  // The blocks the drop places (the dragged selection's tops) and where each goes: its capsule (kNone: its band's level)
  // and its band. Their rects: where the drag has them, the offset rounded as the nudge rounds it.
  const float s = std::max(deviceScale(), 1e-6f);
  float dx = std::round((last_.x - press_.x) / s);
  const float dy = std::round((last_.y - press_.y) / s);
  growTop_.assign(nn, 0);
  thread_local std::vector<uint32_t> tops;
  tops.clear();
  if (dragDevices_.empty()) growTop_[dragNode_] = 1, tops.push_back(dragNode_);
  for (const doc::DeviceId d : dragDevices_)
    if (const uint32_t n = pp.nodeOf(d); n != kNone && n < nn && growTop_[n] == 0) growTop_[n] = 1, tops.push_back(n);
  // BR22.B: top-level blocks stop at the band's left edge (the nudge's rule).
  float liftDx = (last_.x - press_.x) / s;
  if (plan == Plan::InPlace) {
    thread_local std::vector<uint32_t> ids;
    ids.clear();
    for (const uint32_t t : tops) ids.push_back(pp.nodes[t].device.value);
    if (const float held = v.heldAtWall(ids, dx); held != dx) dx = liftDx = std::round(held);
  }
  auto capsuleOf = [&](uint32_t t) { return plan == Plan::InPlace ? pp.nodes[t].capsule : plan == Plan::Into ? into : kNone; };
  auto bandOf = [&](uint32_t t) { return plan == Plan::InPlace ? pp.nodes[t].band : plan == Plan::Into ? pp.nodes[into].band : toBand; };
  thread_local std::vector<uint8_t> affected;
  affected.assign(nb, 0);
  for (const uint32_t t : tops)
    if (bandOf(t) < nb) affected[bandOf(t)] = 1;
  auto rectOf = [&](uint32_t k) -> WorldRect {
    const Node& n = pp.nodes[k];
    if (liftModel_[k] == 1) return {n.x + dx, n.y + dy, n.x + n.w + dx, n.y + n.h + dy};
    if (n.group && n.groupOpen) return growFrame_[k];
    return {n.x, n.y, n.x + n.w, n.y + n.h};
  };
  // Capsules, inner first (a nested one comes after its parent in the model): the layout's growth, from these rects.
  growFrame_.resize(nn);
  for (uint32_t i = static_cast<uint32_t>(nn); i-- > 0;) {
    const Node& c = pp.nodes[i];
    if (!c.group || !c.groupOpen) continue;
    WorldRect r{c.x, c.y, c.x + c.w, c.y + c.h};
    if (liftModel_[i] != 1 && c.band < nb && affected[c.band] != 0) {
      // BR.H: the layout's rule — the frame fits what it holds (with its margins); empty, its slot.
      WorldRect box{1e30f, 1e30f, -1e30f, -1e30f};
      auto add = [&](const WorldRect& q) {
        box.x0 = std::min(box.x0, q.x0), box.x1 = std::max(box.x1, q.x1);
        box.y0 = std::min(box.y0, q.y0), box.y1 = std::max(box.y1, q.y1);
      };
      for (const uint32_t k : c.members)
        if (k < nn && (growTop_[k] == 0 || capsuleOf(k) == i)) add(rectOf(k));
      for (const uint32_t t : tops)  // a block dropped into it
        if (capsuleOf(t) == i && pp.nodes[t].capsule != i) add(rectOf(t));
      r = box.x0 <= box.x1 ? WorldRect{box.x0 - c.fitL, box.y0 - c.fitT, box.x1 + c.fitR, box.y1 + c.fitB}
                           : WorldRect{c.frameX0, c.frameY0, c.frameX1, c.frameY1};
    }
    growFrame_[i] = r;
  }
  // Bands: down to their blocks and right to them (the layout's rule), then the bands under one shift by its growth.
  // BR22.B: what would grow past a band's left edge pushes the band's blocks right instead (the layout's holdWall): the
  // ones not dragged shift, the dragged ones stay that much right of the pointer.
  growWall_.assign(nb, 0.0f);
  for (uint32_t bi = 0; bi < nb; ++bi) {
    const Band& b = pp.bands[bi];
    if (pp.scoped || affected[bi] == 0 || b.folded) continue;
    float left = 1e30f;
    for (const uint32_t d : b.devices)
      if (d < nn && growTop_[d] == 0 && pp.nodes[d].capsule == kNone) left = std::min(left, rectOf(d).x0);
    for (const uint32_t t : tops)
      if (capsuleOf(t) == kNone && bandOf(t) == bi && pp.nodes[t].kind == NodeKind::Device) left = std::min(left, rectOf(t).x0);
    if (left < 1e29f) growWall_[bi] = std::max(0.0f, std::ceil(bandWall(b) - left - 0.01f));
    if (growWall_[bi] > 0.0f)
      for (uint32_t i = 0; i < nn; ++i)
        if (pp.nodes[i].band == bi && pp.nodes[i].group && pp.nodes[i].groupOpen) growFrame_[i].x0 += growWall_[bi], growFrame_[i].x1 += growWall_[bi];
  }
  const float wallNow = dragNode_ < nn && bandOf(dragNode_) < nb ? growWall_[bandOf(dragNode_)] : 0.0f;
  setNodeDrag(liftScene_, {liftDx + wallNow, (last_.y - press_.y) / s});
  growBand_.resize(nb);
  growDelta_.assign(nb, 0.0f);
  growShift_.assign(nb, 0.0f);
  growMixer_.assign(nb, 0.0f);
  auto roundUp4 = [](float x) { return std::ceil(x / 4.0f) * 4.0f; };
  for (uint32_t bi = 0; bi < nb; ++bi) {
    const Band& b = pp.bands[bi];
    growBand_[bi] = {b.x0, b.y, b.x1, b.y + b.h};
    if (pp.scoped || affected[bi] == 0) continue;
    // A mixer the user has not placed sits right of the band's blocks (the layout's placeMixer): it follows them.
    const float wall = growWall_[bi];
    auto placed = [&](uint32_t k) {  // where block k is shown (an opened group's frame has the shift: growFrame_)
      WorldRect q = rectOf(k);
      if (liftModel_[k] == 1 || !(pp.nodes[k].group && pp.nodes[k].groupOpen)) q.x0 += wall, q.x1 += wall;
      return q;
    };
    if (b.mixer < nn && !b.mixerFollows && !pp.mixerColumn && growTop_[b.mixer] == 0) {  // … one the user placed gives way
      const Node& mx = pp.nodes[b.mixer];
      float to = b.mixerPlacedX;
      auto past = [&](uint32_t k) {
        const WorldRect q = placed(k);
        if (mixerGivesWay(to, mx.y, mx.h, q.x0, q.y0, q.y1 - q.y0)) to = std::max(to, q.x1 + metrics::kMixerRoom);
      };
      for (const uint32_t d : b.devices)
        if (growTop_[d] == 0 && pp.nodes[d].capsule == kNone) past(d);
      for (const uint32_t t : tops)
        if (capsuleOf(t) == kNone && bandOf(t) == bi) past(t);
      growMixer_[bi] = to - mx.x;
    }
    if (b.mixer < nn && b.mixerFollows && growTop_[b.mixer] == 0) {
      float right = -1e30f;
      auto reach = [&](uint32_t k) {
        if (k < nn && growTop_[k] == 0 && pp.nodes[k].capsule == kNone) right = std::max(right, placed(k).x1);
      };
      if (b.source != kNone && pp.nodes[b.source].kind != NodeKind::Lane) reach(b.source);
      for (const uint32_t d : b.devices) reach(d);
      for (const uint32_t t : tops)
        if (capsuleOf(t) == kNone && bandOf(t) == bi) right = std::max(right, placed(t).x1);
      growMixer_[bi] = std::max(b.mixerX0, right + metrics::kMixerRoom) - pp.nodes[b.mixer].x;
    }
    const float base = b.y + b.baseH - laneBlock(b);  // TL.1: the circuit's bottom (the lane stays under it)
    float bottom = base - metrics::kBandPad, x1 = b.baseX1;
    auto take = [&](const WorldRect& q, bool down) {
      if (down) bottom = std::max(bottom, q.y1);
      x1 = std::max(x1, q.x1 + 12.0f);
    };
    auto keep = [&](uint32_t k, bool down, float ox) {
      if (k == kNone || k >= nn || growTop_[k] != 0) return;
      WorldRect q = rectOf(k);
      q.x0 += ox, q.x1 += ox;
      take(q, down);
    };
    if (b.source != kNone && pp.nodes[b.source].kind != NodeKind::Lane) keep(b.source, false, 0.0f);
    keep(b.tuning, true, 0.0f);  // BR.tuning-block: an opened tuning block holds the band down too
    for (const uint32_t d : b.devices) keep(d, true, placed(d).x0 - rectOf(d).x0);
    keep(b.mixer, true, growMixer_[bi]);
    keep(b.output, true, growMixer_[bi]);
    for (const uint32_t t : tops)
      if (capsuleOf(t) == kNone && bandOf(t) == bi) take(placed(t), true);
    const float h = b.baseH + std::max(0.0f, roundUp4(bottom + metrics::kBandPad - base));
    growDelta_[bi] = h - b.h;
    growBand_[bi].y1 = b.y + h;
    growBand_[bi].x1 = x1;
  }
  for (uint32_t a = 0; a < nb; ++a) {
    if (growDelta_[a] == 0.0f) continue;
    const float below = pp.bands[a].y + pp.bands[a].h - 0.5f;
    for (uint32_t j = 0; j < nb; ++j)
      if (j != a && pp.bands[j].y >= below) growShift_[j] += growDelta_[a];
  }
  for (uint32_t j = 0; j < nb; ++j) growBand_[j].y0 += growShift_[j], growBand_[j].y1 += growShift_[j];
  // Group containers from those strips (the layout's rule; inner groups first).
  growCont_.resize(nb);
  for (uint32_t i = static_cast<uint32_t>(nb); i-- > 0;) {
    const Band& b = pp.bands[i];
    if (b.kind != doc::TrackKind::Group) {
      growCont_[i] = {b.cx0, b.cy0, b.cx1, b.cy1};
      continue;
    }
    const WorldRect& sb = growBand_[i];
    WorldRect c{sb.x0 - 4.0f, sb.y0 - 4.0f, sb.x1 + 4.0f, sb.y1 + 4.0f};
    if (b.lastMember != kNone)
      for (uint32_t m = i + 1; m <= b.lastMember && m < nb; ++m) {
        const bool grp = pp.bands[m].kind == doc::TrackKind::Group;
        const WorldRect& mb = grp ? growCont_[m] : growBand_[m];
        c.x0 = std::min(c.x0, mb.x0 - 4.0f);
        c.x1 = std::max(c.x1, mb.x1 + 4.0f);
        c.y1 = std::max(c.y1, mb.y1 + 4.0f);
      }
    growCont_[i] = c;
  }
  growing_ = true;
  // What moves without being dragged: everything on a shifted band, a grown capsule's terminals (at its edges). One
  // canvas layer per distinct offset (a few: one per band that grows, two per capsule).
  constexpr uint8_t k0 = circuit::CircuitCanvas::kShiftLayer0;
  auto layerOf = [&](graph::Point2 o) -> uint8_t {
    for (size_t k = 0; k < shiftOffsets_.size(); ++k)
      if (shiftOffsets_[k] == o) return static_cast<uint8_t>(k0 + k);
    if (shiftOffsets_.size() + k0 >= 0xF0) return 0;  // (never: bounded by the bands and capsules)
    shiftOffsets_.push_back(o);
    return static_cast<uint8_t>(k0 + shiftOffsets_.size() - 1);
  };
  for (uint32_t k = 0; k < nn; ++k) {
    if (liftModel_[k] == 1) continue;
    const Node& n = pp.nodes[k];
    graph::Point2 o{0.0f, n.band < nb ? growShift_[n.band] : 0.0f};
    if (n.band < nb && (k == pp.bands[n.band].mixer || k == pp.bands[n.band].output)) o.x = growMixer_[n.band] + columnDx_;
    if (n.band < nb && growWall_[n.band] > 0.0f && (n.kind == NodeKind::Device || n.kind == NodeKind::Terminal || n.kind == NodeKind::Strip)) o.x = growWall_[n.band];
    if (n.kind == NodeKind::Terminal && n.capsule < nn) {
      const Node& c = pp.nodes[n.capsule];
      if (k == c.groupIn) o.x = growFrame_[n.capsule].x0 - c.x;
      else if (k == c.groupOut) o.x = growFrame_[n.capsule].x1 - (c.x + c.w);
    }
    if (n.kind == NodeKind::Strip && n.capsule < nn && pp.nodes[n.capsule].groupOpen) {  // BR22.B: at its frame's bottom right
      const Node& c = pp.nodes[n.capsule];
      o.x = growFrame_[n.capsule].x1 - (c.x + c.w);
      o.y += growFrame_[n.capsule].y1 - (c.y + c.h);
    }
    if (o.x != 0.0f || o.y != 0.0f) liftModel_[k] = layerOf(o);
  }
  for (uint32_t sv = 0; sv < ps.modelNode.size(); ++sv) {
    const uint32_t m = ps.modelNode[sv];
    if (m < nn && liftModel_[m] >= k0) {
      shiftScene_.push_back(sv);
      shiftLayers_.push_back(static_cast<uint8_t>(liftModel_[m] - k0));
    }
  }
  finish();
}

// ---- CI.2: the header column at the canvas's right edge (project_patch_view.h columnShift) ------------------------------

void ProjectCanvas::shiftColumnNodes() {
  const ProjectPatch& pp = view_.patch();
  if (columnDx_ == 0.0f || !pp.mixerColumn) return;
  const float s = std::max(deviceScale(), 1e-6f);
  const ProjectScene& ps = view_.scene();
  auto layerOf = [&](graph::Point2 o) {
    size_t k = 0;
    while (k < shiftOffsets_.size() && !(shiftOffsets_[k] == o)) ++k;
    if (k == shiftOffsets_.size()) shiftOffsets_.push_back(o);
    return static_cast<uint8_t>(k);
  };
  thread_local std::vector<std::pair<uint32_t, uint8_t>> found;  // (scene node, layer): the canvas wants them sorted
  found.clear();
  for (uint32_t bi = 0; bi < pp.bands.size(); ++bi)
    for (const uint32_t n : {pp.bands[bi].mixer, pp.bands[bi].output}) {
      if (n == kNone || pp.nodes[n].folded || n >= ps.sceneNode.size() || ps.sceneNode[n] == kNone || liftModel_[n] == 1) continue;
      const uint8_t k = layerOf({columnDx_, bandLifted(bi) ? (last_.y - press_.y) / s : 0.0f});  // (a dragged band's: with it)
      liftModel_[n] = static_cast<uint8_t>(kShiftLayer0 + k);
      found.emplace_back(ps.sceneNode[n], k);
    }
  std::sort(found.begin(), found.end());
  for (const auto& [n, k] : found) shiftScene_.push_back(n), shiftLayers_.push_back(k);
}

void ProjectCanvas::updateColumn(bool force) {
  const ProjectPatch& pp = view_.patch();
  float dx = 0.0f;
  if (pp.mixerColumn && !pp.bands.empty() && scene() && view_.context().viewPrefs().circuitPinMixers) {
    const float s = deviceScale(), w = static_cast<float>(rect().w);
    const Band& b = pp.bands.front();
    if ((b.headX1 - b.headX0) * s <= kColumnMaxPart * w)
      dx = std::min(0.0f, toWorld({static_cast<float>(rect().right()), 0.0f}).x - b.headX1);
  }
  if (dx == columnDx_ && !force) return;
  const bool moved = dx != columnDx_ || dx != 0.0f;
  columnDx_ = dx;
  if (liftBuilt_ || !moved) return;  // a drag: its next move places them
  shiftScene_.clear();
  shiftLayers_.clear();
  shiftOffsets_.clear();
  liftModel_.assign(dx != 0.0f ? pp.nodes.size() : 0, 0);
  shiftColumnNodes();
  setNodeShift(shiftScene_, shiftLayers_, shiftOffsets_);
  markDirty();
}

void ProjectCanvas::onCaptureLost() {
  if (drag_ == Drag::Cut) {  // bug-wire-cut: as Esc — the cable back
    endCut(false);
    CircuitCanvas::onCaptureLost();
    return;
  }
  endLift();  // TX.block-drag: back in place
  if (drag_ == Drag::Port && portPin_ != kNone) releasePort(portPin_);  // TX.orbit-ports: unpinned, as it was
  portPin_ = kNone;
  portMaybe_ = portMoved_ = portWire_ = false;
  setDrop({});  // CD.1
  if (sticky_) return;  // TX.node-menu: a held cable has no capture (no button is down)
  endMergeEdge();        // BR.AB
  if (drag_ == Drag::Wire || drag_ == Drag::BackWire) clearLooseCable();  // TX.node-menu-fix1
  if (drag_ == Drag::Lane) view_.laneAbort();  // TX.lane-edit (as the arrangement's lanes: no partial edit)
  if (drag_ == Drag::Stretch) endStretch(false);  // DT.3: back to the width at the press
  if (drag_ == Drag::Tap) view_.endTapDrag(false);  // TL.1: the cable back where it left the lane
  if (drag_ == Drag::Route) cancelCableRoute();  // CB.1: the segment back where it was
  if (drag_ == Drag::LaneSize && laneTrack_.valid()) restoreLaneSize();
  if (drag_ == Drag::LaneRuler && view_.laneRuler() != nullptr) cancelLaneRuler(*view_.laneRuler());  // TL.4
  laneStart_.reset();
  leaveOutside(last_);  // TX.free-rack
  if (drag_ != Drag::None) markDirty();
  drag_ = Drag::None;
  dragNode_ = dragBand_ = kNone;
  CircuitCanvas::onCaptureLost();
  updateColumn(true);  // AQ.21: the base cleared every node's shift, the pinned mixer column's too (it vanished)
}

void ProjectCanvas::onInteractionCancelled() {
  if (drag_ == Drag::Cut) endCut(false);  // bug-wire-cut: Esc — the cut cable back exactly, nothing else changed
  endLift();  // TX.block-drag: the blocks back in place, their cables swing back
  if (drag_ == Drag::Port && portPin_ != kNone) releasePort(portPin_);  // TX.orbit-ports: Esc: where it was
  portPin_ = kNone;
  portMaybe_ = portMoved_ = portWire_ = false;
  if (drag_ == Drag::Wire || drag_ == Drag::BackWire || sticky_) clearLooseCable();  // TX.node-menu-fix1
  setDrop({});  // CD.1
  endMergeEdge();                                       // BR.AB
  sticky_ = false;
  if (drag_ == Drag::Lane) view_.laneAbort();  // TX.lane-edit
  if (drag_ == Drag::Stretch) endStretch(false);  // DT.3: Esc: back to the width at the press
  if (drag_ == Drag::Tap) view_.endTapDrag(false);  // TL.1: Esc: the cable back where it left the lane
  if (drag_ == Drag::Route) cancelCableRoute();  // CB.1: Esc: the segment back where it was
  if (drag_ == Drag::LaneSize && laneTrack_.valid()) restoreLaneSize();
  if (drag_ == Drag::LaneRuler && view_.laneRuler() != nullptr) cancelLaneRuler(*view_.laneRuler());  // TL.4
  laneStart_.reset();
  leaveOutside(last_);  // TX.free-rack
  if (drag_ == Drag::Resize) {  // TX.resize: Esc / focus lost: back to the size at the press
    drag_ = Drag::None;
    if (resizeTrack_.valid()) (void)view_.setMixerScale(resizeTrack_, resizeK0_);  // TL.4
    else if (view_.setBlockScale(resizeDevice_, resizeK0_) && resizeFrame_) (void)view_.holdFrame(resizeDevice_, {resizeX0_, resizeY0_});
  }
  if (drag_ != Drag::None) markDirty();
  drag_ = Drag::None;
  dragNode_ = dragBand_ = kNone;
  from_ = {};
  CircuitCanvas::onInteractionCancelled();
  updateColumn(true);  // AQ.21: as onCaptureLost
}

// ---- TX.node-menu ----------------------------------------------------------------------------------------------------

bool ProjectCanvas::backWireHeld() const noexcept {
  const ui::UiTree* t = tree();
  if (t == nullptr || !t->keyHeld(kBackWireKey)) return false;
  const ui::Widget* f = t->focus();
  return f == nullptr || !f->acceptsTextInput();
}

uint32_t ProjectCanvas::edgeAt(Vec2 device) const {
  if (!scene() || !rect().contains(device)) return kNone;
  const circuit::CanvasHit h = hitTest(device);
  const ProjectScene& ps = view_.scene();
  if (h.kind != circuit::CanvasHit::Kind::Wire || h.index >= ps.modelEdge.size()) return kNone;
  return ps.modelEdge[h.index];
}

ProjectCanvas::NodeKey ProjectCanvas::keyOf(uint32_t node) const noexcept {
  const ProjectPatch& pp = view_.patch();
  if (node >= pp.nodes.size()) return {};
  const Node& n = pp.nodes[node];
  return {n.kind, n.device, n.band < pp.bands.size() ? pp.bands[n.band].track : doc::TrackId{}, true};
}

uint32_t ProjectCanvas::findKey(const NodeKey& k) const noexcept {
  if (!k.valid) return kNone;
  const ProjectPatch& pp = view_.patch();
  for (uint32_t i = 0; i < pp.nodes.size(); ++i) {  // rare (a rebuild during a gesture): a linear search
    const Node& n = pp.nodes[i];
    if (n.kind == k.kind && n.device == k.device && n.band < pp.bands.size() && pp.bands[n.band].track == k.track) return i;
  }
  return kNone;
}

void ProjectCanvas::beforeRebuild() {
  const ProjectPatch& pp = view_.patch();
  // TX.orbit-ports: a port's slide holds scene indices; a rebuild under it ends it (the new scene drops the hold).
  if (drag_ == Drag::Port) {
    drag_ = Drag::None;
    portPin_ = kNone;
    portMoved_ = false;
  }
  portMaybe_ = portWire_ = false;
  keepNode_ = keyOf(dragNode_);
  keepBand_ = dragBand_ < pp.bands.size() ? pp.bands[dragBand_].track : doc::TrackId{};
  keepFrom_ = from_.valid() ? keyOf(from_.node) : NodeKey{};
  keepFromPort_.clear();
  keepFromInput_ = from_.input;
  if (keepFrom_.valid && from_.node < pp.nodes.size()) {
    const Node& n = pp.nodes[from_.node];
    const std::vector<Port>& ports = from_.input ? n.inputs : n.outputs;
    if (from_.port < ports.size()) keepFromPort_ = ports[from_.port].name;
  }
}

void ProjectCanvas::afterRebuild() {
  renameMoved();
  const ProjectPatch& pp = view_.patch();
  bool lost = false;
  if (keepNode_.valid) {
    dragNode_ = findKey(keepNode_);
    lost = lost || dragNode_ == kNone;
  } else {
    dragNode_ = kNone;
  }
  if (keepBand_.valid()) {
    dragBand_ = pp.bandOf(keepBand_);
    lost = lost || dragBand_ == kNone;
  } else {
    dragBand_ = kNone;
  }
  if (keepFrom_.valid) {
    from_ = {};
    if (const uint32_t n = findKey(keepFrom_); n != kNone) {
      const int32_t k = keepFromInput_ ? pp.nodes[n].input(keepFromPort_) : pp.nodes[n].output(keepFromPort_);
      if (k >= 0) from_ = {n, static_cast<uint32_t>(k), keepFromInput_};
    }
    lost = lost || (!from_.valid() && (drag_ == Drag::Wire || sticky_));
  }
  // CD.1: a drag's place in the path: found again on the next move (its indices are the model's).
  drop_ = {};
  dropRestKnown_ = false;
  // BR.AB: likewise the cable a VCA drop is over (its kept selection's scene indices went with the old scene).
  mergeEdge_ = kNone;
  mergeKeep_ = {};
  keepNode_ = keepFrom_ = {};
  keepBand_ = {};
  const bool indexed = drag_ == Drag::Wire || drag_ == Drag::MaybeMoveDevice || drag_ == Drag::MoveDevice || drag_ == Drag::Nudge ||
                       drag_ == Drag::MaybeMoveMixer || drag_ == Drag::MoveMixer || drag_ == Drag::MaybeMoveAlone;
  if (lost && (indexed || sticky_)) {
    // What the gesture held went away (an undo, another edit): it ends here, without an edit (its release does nothing).
    endLift();
    if (drag_ == Drag::Wire || drag_ == Drag::BackWire || sticky_) clearLooseCable();
    drag_ = Drag::None;
    sticky_ = false;
    dragNode_ = dragBand_ = kNone;
    from_ = {};
    markDirty();
    return;
  }
  // TX.block-drag: the new scene dropped the lift (its nodes are new): lifted again for a drag that goes on.
  liftBuilt_ = false;
  liftModel_.clear();
  liftScene_.clear();
  if (liftDragging()) liftDrag();
  else updateColumn(true);  // CI.2
  // bug-wire-cut: the halves' ports found again (by the wire's ends); a cut whose gesture went (a reset) ends.
  if (drag_ == Drag::Cut) {
    if (!view_.context().store().inGesture()) {
      clearLooseCable(kCutSourceSlot);
      clearLooseCable(kCutTargetSlot);
      drag_ = Drag::None;
      cutSrc_ = cutDst_ = false;
      from_ = {};
      markDirty();
      return;
    }
    cutResolve();
    updateCut(pointer_);
  }
}

bool ProjectCanvas::cuttableEdge(uint32_t edge) const noexcept {
  const ProjectPatch& pp = view_.patch();
  if (edge >= pp.edges.size()) return false;
  const EdgeKind k = pp.edges[edge].kind;
  return k == EdgeKind::Chain || k == EdgeKind::Modulation;
}

void ProjectCanvas::rememberSource() {
  const ProjectPatch& pp = view_.patch();
  fromDevice_ = {};
  fromNotes_ = {};
  fromPort_.clear();
  if (!from_.valid() || from_.node >= pp.nodes.size()) return;
  const Node& n = pp.nodes[from_.node];
  if (from_.port < n.outputs.size()) fromPort_ = n.outputs[from_.port].name;
  if (isTrackSource(n)) fromNotes_ = pp.bands[n.band].track;
  else fromDevice_ = n.device;
}

bool ProjectCanvas::resolveSource() {
  view_.sync();
  const ProjectPatch& pp = view_.patch();
  from_ = {};
  uint32_t node = kNone;
  if (fromNotes_.valid()) {
    const uint32_t b = pp.bandOf(fromNotes_);
    if (b != kNone) node = pp.bands[b].source;
  } else if (fromDevice_.valid()) {
    node = pp.nodeOf(fromDevice_);
  }
  if (node == kNone) return false;
  const int32_t k = pp.nodes[node].output(fromPort_);
  if (k < 0) return false;
  from_ = {node, static_cast<uint32_t>(k), false};
  return true;
}

bool ProjectCanvas::pressBackWire(const ui::PointerEvent& e) {
  const ProjectPatch& pp = view_.patch();
  backDevice_ = {};
  backModule_ = {};
  backPlain_ = false;
  edgeGhost_ = {};
  backParam_.clear();
  if (const PinHit pin = pinAt(e.pos); pin.valid() && pin.input && pin.node < pp.nodes.size()) {
    const Node& t = pp.nodes[pin.node];
    if (const Port* q = wireTarget(t, pin.port)) {
      backParam_ = q->name;
      backDevice_ = t.device;
      backModule_ = t.device;
      if (const size_t at = backParam_.rfind('@'); at != std::string::npos && t.group) {
        backDevice_ = doc::DeviceId{static_cast<uint32_t>(std::stoul(backParam_.substr(at + 1)))};
        backParam_.resize(at);
      }
      backWorld_ = portWorld(pin.node, pin.port, true);  // TX.orbit-ports: an orbiting port where it is
      backStart_ = toDevice(backWorld_);
    }
  }
  if (!backDevice_.valid())
    if (const FaceParamHit fh = faceParamAt(e.pos); !fh.param.empty() && fh.node < view_.scene().modelNode.size()) {
      const uint32_t mn = view_.scene().modelNode[fh.node];
      if (mn < pp.nodes.size() && (pp.nodes[mn].kind == NodeKind::Device || pp.nodes[mn].kind == NodeKind::Strip) &&
          fh.param != doc::kGroupMixSetting) {
        backDevice_ = pp.nodes[mn].device;
        backParam_ = fh.param;
        backStart_ = e.pos;
        backWorld_ = faceControlPoint(fh.node, fh.param, toWorld(e.pos)).value_or(toWorld(e.pos));
      }
    }
  if (!backDevice_.valid()) return false;
  if (tree()) tree()->setFocus(this);
  drag_ = Drag::BackWire;
  press_ = last_ = e.pos;
  updateLoose(e.pos);  // TX.node-menu-fix1: the real cable comes out of the param
  markDirty();
  return true;
}

void ProjectCanvas::updateLoose(Vec2 pos) {
  const ProjectPatch& pp = view_.patch();
  graph::Point2 port{}, to = toWorld(pos);
  circuit::WireStyle style;
  bool snapped = false;
  if (drag_ == Drag::Wire && from_.valid() && from_.node < pp.nodes.size() && !from_.input) {
    const Node& n = pp.nodes[from_.node];
    port = portWorld(from_.node, from_.port, false);  // where its cable will start (TX.orbit-ports: an orbiting port now)
    if (n.kind == NodeKind::Lane && laneStart_) port = *laneStart_;  // TL.1: where it was drawn up from the lane's edge
    style.notes = isNoteSource(pp, n);
    if (wireRefusal(pos) == nullptr && (n.kind == NodeKind::Device || n.kind == NodeKind::Terminal || style.notes)) {
      // Snapped onto what a release here connects: an input pin (that port), a face's / panel's control (its param).
      const PinHit t = pinAt(pos);
      if (t.valid() && t.input && t.node < pp.nodes.size() && t.node != from_.node && wireEnd(pp.nodes[t.node])) {
        if (const Port* q = wireTarget(pp.nodes[t.node], t.port)) {
          to = portWorld(t.node, t.port, true);
          style.modulation = q->param;
          snapped = true;
        }
      }
      if (!snapped)
        if (const FaceParamHit fh = faceParamAt(pos); !fh.param.empty() && fh.node < view_.scene().modelNode.size() &&
                                                      view_.scene().modelNode[fh.node] != from_.node)
          if (const std::optional<graph::Point2> c = faceControlPoint(fh.node, fh.param, port)) {
            to = *c;
            style.modulation = true;
            snapped = true;
          }
    }
  } else if (drag_ == Drag::BackWire && backDevice_.valid()) {
    port = backWorld_;
    style.modulation = true;
    edgeGhost_ = {};
    // Snapped onto the output a release here would drive the param from: an output pin, or a block's main output.
    if (const PinHit pin = pinAt(pos); pin.valid() && !pin.input && pin.node < pp.nodes.size()) {
      const Node& n = pp.nodes[pin.node];
      if ((n.kind == NodeKind::Device || n.kind == NodeKind::Terminal || isNoteSource(pp, n)) && n.device != backDevice_ &&
          !(isNoteSource(pp, n) && pin.port == 0)) {
        to = portWorld(pin.node, pin.port, false);
        style.notes = isNoteSource(pp, n);
        snapped = true;
      }
    } else if (const EdgeInput ei = edgeInputAt(pos); ei.valid()) {  // MX.17: the area's left edge: a new input there
      edgeGhost_ = ei;
      to = ei.at;
      style.modulation = false;
      snapped = true;
    } else if (const uint32_t b = wireDropAt(pos); b != kNone && pp.nodes[b].kind == NodeKind::Device && pp.nodes[b].device != backDevice_ &&
                                                  pp.nodes[b].device != backModule_) {
      const Node& n = pp.nodes[b];
      const circuit::MainPorts mp = view_.mainPorts(n.device);
      if (const int32_t k = mp.out.empty() ? -1 : n.output(mp.out); k >= 0) {
        to = portWorld(b, static_cast<uint32_t>(k), false);
        snapped = true;
      }
    }
  } else {
    return;
  }
  setLooseCable(port, to, style, snapped);
}

ProjectCanvas::EdgeInput ProjectCanvas::edgeInputAt(Vec2 pos) const {
  EdgeInput out;
  if (!backModule_.valid()) return out;  // (asked during a backwards cable and at its release: drag_ is over by then)
  const ProjectPatch& pp = view_.patch();
  // The block the cable's pin is on, now (by its device: the model may have been rebuilt under the drag), and the Math
  // module whose circuit area holds it.
  const uint32_t n = pp.nodeOf(backModule_);
  if (n == kNone || n >= pp.nodes.size()) return out;
  const uint32_t owner = pp.nodes[n].capsule;
  if (owner == kNone || owner >= pp.nodes.size() || !pp.nodes[owner].circuit) return out;
  const Node& o = pp.nodes[owner];
  const graph::Point2 w = toWorld(pos);
  const float strip = kEdgeInputPx / std::max(1e-3f, deviceScale());
  if (w.y < o.areaY || w.y > o.areaY + o.areaH || std::fabs(w.x - o.areaX) > strip) return out;
  const doc::Project& p = *view_.context().doc();
  const std::optional<uint32_t> letter = doc::ops::mathFreeLetter(p, o.device);
  if (!letter) return out;
  out.node = owner;
  out.group = o.device;
  out.at = {o.areaX, w.y};
  out.letter = *letter;
  return out;
}

void ProjectCanvas::finishBackWire(Vec2 pos) {
  ProjectPatchView& v = view_;
  const ProjectPatch& pp = v.patch();
  if (!backDevice_.valid()) return;
  // Onto an output pin (a device's, a group's In, a note output): that output drives the param.
  if (const PinHit pin = pinAt(pos); pin.valid() && !pin.input && pin.node < pp.nodes.size()) {
    const Node& n = pp.nodes[pin.node];
    std::string port = pin.port < n.outputs.size() ? n.outputs[pin.port].name : std::string();
    if (isNoteSource(pp, n)) {
      if (pin.port == 0) v.context().setStatus("Wire: drag from a note output (Hz, gate, velocity), not the notes");
      else (void)v.connectNotes(pp.bands[n.band].track, port, backDevice_, backParam_);
      return;
    }
    if (n.kind == NodeKind::Device || n.kind == NodeKind::Terminal) {
      doc::DeviceId from = n.device;
      if (const size_t at = port.rfind('@'); at != std::string::npos && n.group) {
        from = doc::DeviceId{static_cast<uint32_t>(std::stoul(port.substr(at + 1)))};
        port.resize(at);
      }
      (void)v.connect(from, port, backDevice_, backParam_);
      return;
    }
    v.context().setStatus("Wire: drop a backwards cable on a device's output");
    return;
  }
  // MX.17: onto the left edge of the Math module's circuit area the pin is in: a new input of that module.
  if (const EdgeInput ei = edgeInputAt(pos); ei.valid()) {
    (void)v.addMathInput(ei.group, backDevice_, backParam_);
    return;
  }
  // Onto a block: its main output (BR.B: inside an opened group, its frame is the space there).
  if (const uint32_t n = wireDropAt(pos); n != kNone) {
    const Node& nd = pp.nodes[n];
    if (nd.kind != NodeKind::Device || nd.device == backDevice_ || nd.device == backModule_) return;
    // (MX.17: not the module whose circuit area the pin is in — its own output into its inside is no connection a drop
    // on the area's empty space means)
    if (const uint32_t inner = pp.nodeOf(backModule_); inner != kNone && inner < pp.nodes.size() && pp.nodes[inner].capsule == n) return;
    const circuit::MainPorts mp = v.mainPorts(nd.device);
    if (mp.out.empty()) {
      v.context().setStatus("Wire: " + nd.title + " has no output");
      return;
    }
    (void)v.connect(nd.device, mp.out, backDevice_, backParam_);
    return;
  }
  if (!rect().contains(pos)) return;
  // Empty space: the menu offers sources first; the new node's main output drives the param.
  ProjectPatchView::SpawnLink link;
  link.kind = ProjectPatchView::SpawnLink::Kind::IntoParam;
  link.device = backDevice_;
  link.port = backParam_;
  menuFromDrop_ = v.openSpawnMenu(pos, link) != nullptr;
}

// ---- BR.AB / BR.AC: a cable dropped on a cable — a VCA there, the two cables summed into its In ----------------------

uint32_t ProjectCanvas::mergeEdgeAt(Vec2 pos) const {
  const ProjectPatch& pp = view_.patch();
  if (!from_.valid() || from_.input || from_.node >= pp.nodes.size() || !rect().contains(pos)) return kNone;
  const Node& a = pp.nodes[from_.node];
  if (!(a.kind == NodeKind::Device || a.kind == NodeKind::Terminal || isTrackSource(a)) || from_.port >= a.outputs.size()) return kNone;
  // On the cable itself: a jack, a block (its params, its menu), a mixer or an Audio In keeps the drop as before.
  if (pinAt(pos).valid() || wireDropAt(pos) != kNone || audioInAt(pos) != kNone || view_.panelWindowAt(pos) != nullptr) return kNone;
  if (const uint32_t n = nodeAt(pos); n != kNone && !(pp.nodes[n].group && pp.nodes[n].groupOpen)) return kNone;
  const uint32_t edge = edgeAt(pos);
  if (!cuttableEdge(edge) || !pp.edges[edge].wire.valid()) return kNone;
  // Not a cable of the output it is drawn from (its signal added to itself: a slip off the port, not a merge).
  if (pp.edges[edge].from == from_.node && pp.edges[edge].fromPort == from_.port) return kNone;
  return edge;
}

static constexpr std::string_view kMergeHint = "Drop on the cable: merge into it (a VCA there, both cables into its In: they sum)";

void ProjectCanvas::updateMergeEdge(Vec2 pos) {
  const uint32_t edge = mergeEdgeAt(pos);
  if (edge == mergeEdge_) return;
  if (mergeEdge_ == kNone) mergeKeep_ = selection();
  mergeEdge_ = edge;
  if (edge == kNone) {
    select(mergeKeep_.nodes, mergeKeep_.wires);
    mergeKeep_ = {};
    if (view_.context().status() == kMergeHint) view_.context().setStatus("");  // BR22.H: (it stayed for good)
  } else {
    // The cable the VCA would go into is shown selected; the status line says so.
    const ProjectScene& ps = view_.scene();
    for (uint32_t w = 0; w < ps.modelEdge.size(); ++w)
      if (ps.modelEdge[w] == edge) {
        const uint32_t one[1] = {w};
        select({}, one);
        break;
      }
    view_.context().setStatus(std::string(kMergeHint));
  }
  markDirty();
}

void ProjectCanvas::endMergeEdge() {
  if (mergeEdge_ == kNone) return;
  mergeEdge_ = kNone;
  select(mergeKeep_.nodes, mergeKeep_.wires);
  mergeKeep_ = {};
  if (view_.context().status() == kMergeHint) view_.context().setStatus("");
  markDirty();
}

// ---- bug-wire-cut: X cuts a cable, its halves hang on the pointer ----------------------------------------------------

ProjectCanvas::PinHit ProjectCanvas::cutEnd(bool source) const {
  // The model's own reading of a wire's ends (model.cpp: the edges), so a half hangs where the cable was drawn.
  const ProjectPatch& pp = view_.patch();
  const doc::Wire& w = cutWire_;
  auto key = [](const Node& n, doc::DeviceId d, const std::string& port) {  // a closed group's member: "<port>@<id>"
    return n.device == d ? port : port + "@" + std::to_string(d.value);
  };
  if (source) {
    uint32_t a = kNone;
    int32_t k = -1;
    if (w.fromNoteSource()) {
      const uint32_t b = pp.bandOf(w.noteSource);
      if (b == kNone || pp.bands[b].source == kNone) return {};
      a = pp.bands[b].source;
      k = w.port.empty() ? 0 : pp.nodes[a].output(w.port);
    } else {
      a = pp.nodeOf(w.from);
      if (a == kNone) return {};
      if (pp.nodes[a].group && pp.nodes[a].device == w.from && w.port == doc::kGroupInPort && pp.nodes[a].groupOpen) a = pp.nodes[a].groupIn;
      if (a == kNone || a >= pp.nodes.size()) return {};
      k = w.port.empty() && pp.nodes[a].device == w.from ? 0 : pp.nodes[a].output(key(pp.nodes[a], w.from, w.port));
    }
    if (k < 0 || static_cast<size_t>(k) >= pp.nodes[a].outputs.size()) return {};
    return {a, static_cast<uint32_t>(k), false};
  }
  if (w.toMixer()) {
    const uint32_t b = pp.bandOf(w.mixer);
    if (b == kNone || pp.bands[b].mixer == kNone) return {};
    return {pp.bands[b].mixer, 0, true};
  }
  uint32_t b = pp.nodeOf(w.to);
  if (b == kNone) return {};
  if (pp.nodes[b].group && pp.nodes[b].device == w.to && w.param == doc::kGroupOutPort && pp.nodes[b].groupOpen) b = pp.nodes[b].groupOut;
  if (b == kNone || b >= pp.nodes.size()) return {};
  const Node& n = pp.nodes[b];
  const int32_t k = w.param.empty() && n.device == w.to ? n.mainIn : n.input(key(n, w.to, w.param));
  if (k < 0 || static_cast<size_t>(k) >= n.inputs.size()) return {};
  return {b, static_cast<uint32_t>(k), true};
}

void ProjectCanvas::cutResolve() {
  const ProjectPatch& pp = view_.patch();
  const PinHit s = cutEnd(true);
  from_ = cutSrc_ ? s : PinHit{};  // the source half's output (wireRefusal, finishWire read it)
  // (TL.1: a lane's cable leaves its top edge where it was drawn: that place is kept)
  if (s.valid() && pp.nodes[s.node].kind != NodeKind::Lane) cutSrcAt_ = portWorld(s.node, s.port, false);
  if (const PinHit t = cutEnd(false); t.valid() && t.port < pp.nodes[t.node].inputs.size()) {
    const Port& q = pp.nodes[t.node].inputs[t.port];
    std::optional<graph::Point2> c;
    const uint32_t sn = t.node < view_.scene().sceneNode.size() ? view_.scene().sceneNode[t.node] : kNone;
    if (q.anchored && sn != kNone) c = faceControlPoint(sn, q.name, toWorld(pointer_));  // a face's control: its rim
    cutDstAt_ = c ? *c : portWorld(t.node, t.port, true);
  }
}

// CB.1: a left press on a free segment of an orthogonal cable whose route can be stored (a document wire's stretch).
bool ProjectCanvas::routePress(const ui::PointerEvent& e) {
  ProjectPatchView& v = view_;
  const ProjectPatch& pp = v.patch();
  if (pinAt(e.pos).valid()) return false;
  const CableSegment sgm = cableSegmentAt(e.pos);
  if (!sgm.free()) return false;
  const ProjectScene& ps = v.scene();
  const uint32_t edge = sgm.wire < ps.modelEdge.size() ? ps.modelEdge[sgm.wire] : kNone;
  if (edge >= pp.edges.size() || !pp.edges[edge].routable) return false;
  if (e.clickCount >= 2) {
    (void)v.resetCableRoute(edge, sgm.slot);
    swallowUp_ = false;
    return true;
  }
  (void)CircuitCanvas::onPointer(e);  // selects the cable
  press_ = last_ = e.pos;
  routeSeg_ = sgm;
  drag_ = Drag::MaybeRoute;
  return true;
}

bool ProjectCanvas::startCut(uint32_t edge, Vec2 at) {
  ProjectPatchView& v = view_;
  const ProjectPatch& pp = v.patch();
  if (drag_ != Drag::None || sticky_ || edge >= pp.edges.size()) return false;
  const Edge& e = pp.edges[edge];
  const doc::Wire* w = e.wire.valid() ? doc::findWire(*v.context().doc(), e.wire) : nullptr;
  if (w == nullptr || e.kind == EdgeKind::Route || e.kind == EdgeKind::Send) {
    v.context().setStatus("Cut: a route or a send is a bus into a mix (X cuts a cable between blocks)");
    return false;
  }
  doc::DocumentStore& st = v.context().store();
  if (st.inGesture() || !st.beginGesture("Cut Cable")) return false;
  cutWire_ = *w;
  cutStyle_ = {};
  if (const ProjectScene& ps = v.scene(); ps.scene)
    for (uint32_t i = 0; i < ps.modelEdge.size() && i < ps.scene->wires.size(); ++i)
      if (ps.modelEdge[i] == edge) {
        cutStyle_ = ps.scene->wires[i].style;  // both halves look like the cable they were
        break;
      }
  cutSrcAt_ = e.points.empty() ? toWorld(at) : e.points.front();  // (where the cable was drawn: until its ports resolve)
  cutDstAt_ = e.points.empty() ? toWorld(at) : e.points.back();
  pointer_ = last_ = at;
  if (tree()) tree()->setFocus(this);
  drag_ = Drag::Cut;
  cutSrc_ = cutDst_ = true;
  cutResolve();  // (the ports while the wire still holds them: a closed group's member port goes with it)
  const doc::WireId one[1] = {cutWire_.id};
  if (!v.apply(doc::ops::deleteWires(*v.context().doc(), one), "Cut")) {
    drag_ = Drag::None;
    cutSrc_ = cutDst_ = false;
    from_ = {};
    (void)st.cancelGesture();
    return false;
  }
  v.sync();  // (afterRebuild: cutResolve on the model without the wire)
  updateCut(at);
  v.context().setStatus("Cut: click an input or a control for the cable from its output, an output for the cable into its input "
                        "(either order); empty canvas lets go of what still hangs; Esc puts the cable back");
  markDirty();
  return true;
}

void ProjectCanvas::updateCut(Vec2 pos) {
  if (drag_ != Drag::Cut) return;
  const ProjectPatch& pp = view_.patch();
  const graph::Point2 w = toWorld(pos);
  graph::Point2 srcTo = w, dstTo = w;
  bool srcSnap = false, dstSnap = false;
  const PinHit pin = pinAt(pos);
  // The target half onto an output it may be driven from (a cable dragged into its input: dropRefusal's rules).
  if (cutDst_ && pin.valid() && !pin.input && pin.node < pp.nodes.size()) {
    const PinHit t = cutEnd(false);
    const bool onPin = t.valid() && t.port < pp.nodes[t.node].inputs.size() && !pp.nodes[t.node].inputs[t.port].anchored;
    if (!t.valid() || dropRefusal(pin, t.node, onPin, t.port) == nullptr) {
      const Node& a = pp.nodes[pin.node];
      if (a.kind == NodeKind::Device || a.kind == NodeKind::Terminal || isTrackSource(a)) {
        dstTo = portWorld(pin.node, pin.port, false);
        dstSnap = true;
      }
    }
  }
  // The source half onto what a click connects it to: an input pin, a face's / panel's control (as updateLoose).
  if (cutSrc_ && from_.valid() && !(pin.valid() && !pin.input) && wireRefusal(pos) == nullptr) {
    if (pin.valid() && pin.input && pin.node < pp.nodes.size() && pin.node != from_.node && wireEnd(pp.nodes[pin.node]) &&
        wireTarget(pp.nodes[pin.node], pin.port) != nullptr) {
      srcTo = portWorld(pin.node, pin.port, true);
      srcSnap = true;
    } else if (const FaceParamHit fh = faceParamAt(pos); !fh.param.empty() && fh.node < view_.scene().modelNode.size() &&
                                                         view_.scene().modelNode[fh.node] != from_.node) {
      if (const std::optional<graph::Point2> c = faceControlPoint(fh.node, fh.param, cutSrcAt_)) {
        srcTo = *c;
        srcSnap = true;
      }
    }
  }
  // (each damages its own box; a snap's change repaints: setLooseCable)
  if (cutSrc_) setLooseCable(cutSrcAt_, srcTo, cutStyle_, srcSnap, kCutSourceSlot);
  if (cutDst_) setLooseCable(cutDstAt_, dstTo, cutStyle_, dstSnap, kCutTargetSlot);
}

bool ProjectCanvas::cutConnectSource(Vec2 pos) {
  ProjectPatchView& v = view_;
  const ProjectPatch& pp = v.patch();
  const doc::Snapshot before = v.context().doc();
  // As a cable dragged from that output and released here: its rules and refusals (with the status line's reason).
  if (from_.valid())
    if (const char* why = wireRefusal(pos)) {
      v.context().setStatus(why);
      return false;
    }
  const PinHit pin = pinAt(pos);
  if (from_.valid() && pin.valid() && pin.input) {
    // Onto an input pin: finishWire's own connection (a main input, an instrument's notes, a closed group's member).
    if (cutWire_.fromNoteSource() && cutWire_.tap)  // TL.1: it leaves the lane where it did
      if (const uint32_t b = pp.bandOf(cutWire_.noteSource); b != kNone)
        v.pendingTap_ = ProjectPatchView::PendingTap{cutWire_.noteSource, pp.bands[b].x0 + *cutWire_.tap};
    menuFromDrop_ = false;
    finishWire(pos);
    v.pendingTap_.reset();
  } else {
    // A mixer or a control (wireTargetAt: finishWire's targets, never its param menu), or an input pin while the
    // source's port is not in the model (a closed group's member port shows only while a cable leaves it): the wire
    // from the document's own source end.
    doc::Wire nw;
    nw.from = cutWire_.from;
    nw.noteSource = cutWire_.noteSource;
    nw.port = cutWire_.port;
    nw.tap = cutWire_.tap;
    if (const uint32_t to = mixerAt(pos); to != kNone) {
      nw.mixer = pp.bands[pp.nodes[to].band].track;
    } else {
      const ProjectPatchView::WireTarget t = v.wireTargetAt(pos);
      if (!t.device.valid()) {
        v.context().setStatus("Cut: drop the cable on a device's parameter or input (or a group's Out, a track's mixer)");
        return false;
      }
      nw.to = t.device;
      nw.param = t.param;
    }
    (void)v.connectEnds(std::move(nw));
  }
  v.sync();
  return v.context().doc() != before;
}

bool ProjectCanvas::cutConnectTarget(const PinHit& out) {
  ProjectPatchView& v = view_;
  const ProjectPatch& pp = v.patch();
  if (!out.valid() || out.input || out.node >= pp.nodes.size() || out.port >= pp.nodes[out.node].outputs.size()) return false;
  const Node& a = pp.nodes[out.node];
  // As a cable dragged into the old input from that output: the same rules (dropRefusal), then the declared types
  // (connectEnds).
  const PinHit t = cutEnd(false);
  const bool onPin = t.valid() && t.port < pp.nodes[t.node].inputs.size() && !pp.nodes[t.node].inputs[t.port].anchored;
  const char* why = t.valid() ? dropRefusal(out, t.node, onPin, t.port) : nullptr;
  if (why == nullptr && !(a.kind == NodeKind::Device || a.kind == NodeKind::Terminal || isTrackSource(a)))
    why = "Wire: a mixer's output is a route or a send (a cable starts at a block's output)";
  if (why != nullptr) {
    v.context().setStatus(why);
    return false;
  }
  doc::Wire nw;
  nw.to = cutWire_.to;
  nw.param = cutWire_.param;
  nw.mixer = cutWire_.mixer;
  nw.port = isTrackSource(a) && out.port == 0 ? std::string() : a.outputs[out.port].name;  // a track's own signal: kMainPort
  if (isTrackSource(a)) {
    nw.noteSource = pp.bands[a.band].track;
  } else {
    nw.from = a.device;
    if (const size_t at = nw.port.rfind('@'); a.group && at != std::string::npos) {  // a closed group's member
      nw.from = doc::DeviceId{static_cast<uint32_t>(std::stoul(nw.port.substr(at + 1)))};
      nw.port.resize(at);
    }
  }
  const doc::Snapshot before = v.context().doc();
  (void)v.connectEnds(std::move(nw));
  v.sync();
  return v.context().doc() != before;
}

void ProjectCanvas::cutPress(Vec2 pos) {
  ProjectPatchView& v = view_;
  const ProjectPatch& pp = v.patch();
  const PinHit pin = pinAt(pos);
  const uint32_t node = nodeAt(pos);
  const bool output = pin.valid() && !pin.input;
  const bool input = !output && ((pin.valid() && pin.input) || !faceParamAt(pos).param.empty() ||
                                 mixerAt(pos) != kNone);
  const bool body = node != kNone && !(pp.nodes[node].group && pp.nodes[node].groupOpen);  // (an opened capsule: space)
  if (!output && !input && !body) {  // empty canvas: what still hangs goes
    endCut(true);
    return;
  }
  v.context().setStatus("");  // (a refusal below says why)
  bool made = false;
  if (output) {
    if (!cutDst_) {
      v.context().setStatus("Cut: the cable from the output is waiting for an input — click an input, a param pin or a control");
    } else if (cutConnectTarget(pin)) {
      cutDst_ = false;
      dropLooseCable(kCutTargetSlot);  // the new cable takes its motion over
      made = true;
    }
  } else if (input) {
    if (!cutSrc_) {
      v.context().setStatus("Cut: the cable into the input is waiting for an output — click an output port");
    } else if (cutConnectSource(pos)) {
      cutSrc_ = false;
      dropLooseCable(kCutSourceSlot);
      made = true;
    }
  } else {
    v.context().setStatus("Cut: click a port or a control to connect a half, empty canvas to let go");
  }
  if (!made && (output || input) && v.context().status().empty())
    v.context().setStatus("Cut: that does not take this cable (it keeps hanging)");
  if (!cutSrc_ && !cutDst_) {
    endCut(true);
    return;
  }
  cutResolve();
  updateCut(pos);
}

void ProjectCanvas::endCut(bool keep) {
  if (drag_ != Drag::Cut) return;
  drag_ = Drag::None;
  // Halves still hanging go at once (a connected one was dropped: its new cable took its motion over).
  if (cutSrc_) clearLooseCable(kCutSourceSlot);
  if (cutDst_) clearLooseCable(kCutTargetSlot);
  cutSrc_ = cutDst_ = false;
  from_ = {};
  // keep: one undo step (the cut and what its halves connected); Esc: the cable back as it was, nothing else changed.
  doc::DocumentStore& st = view_.context().store();
  if (st.inGesture()) (void)(keep ? st.commitGesture() : st.cancelGesture());
  view_.sync();
  hoverCursor_ = pressCursor(pointer_);
  markDirty();
}

void ProjectCanvas::onFrame(double now) {
  CircuitCanvas::onFrame(now);
  if (rename_.editing() && blockOf(renameDevice_) == kNone) rename_.end(false);
  rename_.frame();
  if (flip_.valid()) {  // FD.11: the page flip (frames only while it runs)
    if (flipT0_ < 0.0) flipT0_ = now;
    flipP_ = static_cast<float>(std::clamp((now - flipT0_) / kPageFlipSeconds, 0.0, 1.0));
    markDirty();
    if (flipP_ < 1.0f) requestFrame();
    else flip_ = {};
  }
  if (drag_ == Drag::Cut) {  // an orbiting port turns to its remaining cables after the cut: its half follows it
    cutResolve();
    updateCut(last_);
  }
}

void ProjectCanvas::onFocusChanged(bool focused) {
  CircuitCanvas::onFocusChanged(focused);
  if (!focused && drag_ == Drag::Cut) endCut(false);  // focus went elsewhere: as Esc (a gesture must not stay open)
}

// ---- BR21.D: the warning marks' tooltips --------------------------------------------------------------------------

void ProjectCanvas::warnMarks(std::vector<WarnMark>& out, float us) const {
  out.clear();
  if (!scene()) return;
  const ProjectPatch& pp = view_.patch();
  const Lod level = lod();
  const bool near = level == Lod::Near;
  const bool errors = level != Lod::Far && view_.context().anyWireErrors();
  if (!near && !errors) return;
  const int32_t bw = static_cast<int32_t>(std::round(10.0f * us)), bh = static_cast<int32_t>(std::round(12.0f * us));
  const int32_t gap = static_cast<int32_t>(std::round(3.0f * us));
  const int32_t ew = static_cast<int32_t>(std::round(14.0f * us)), eh = static_cast<int32_t>(std::round(16.0f * us));
  const int32_t egap = static_cast<int32_t>(std::round(4.0f * us));
  for (uint32_t i = 0; i < pp.nodes.size(); ++i) {
    const Node& n = pp.nodes[i];
    if (!shownNode(n)) continue;
    // (An opened capsule's main ports are its terminals' sockets: their marks are drawn once, there.)
    if (near && !(n.group && n.groupOpen))
      for (uint32_t side = 0; side < 2; ++side) {
        const std::vector<Port>& ports = side == 0 ? n.inputs : n.outputs;
        for (uint32_t k = 0; k < ports.size(); ++k) {
          const bool notes = side == 0 && ports[k].notesRefused;  // BR20.A: a note-less In cable
          if (!ports[k].deadEnd && !notes) continue;
          const Vec2 c = toDevice(portWorld(i, k, side == 0));
          const int32_t x0 = side == 0 ? static_cast<int32_t>(c.x) - bw - gap : static_cast<int32_t>(c.x) + gap;
          out.push_back({ui::IRect{x0, static_cast<int32_t>(c.y) - bh - gap, bw, bh}, i, k, side == 0,
                         ports[k].deadEnd ? WarnMark::Kind::DeadEnd : WarnMark::Kind::NotesRefused});
        }
      }
    if (errors)
      for (uint32_t k = 0; k < n.inputs.size(); ++k) {
        if (!n.inputs[k].refused) continue;
        const Vec2 c = toDevice(portWorld(i, k, true));
        out.push_back({ui::IRect{static_cast<int32_t>(c.x) - ew - egap, static_cast<int32_t>(c.y) - eh - egap, ew, eh}, i, k, true,
                       WarnMark::Kind::Refused});
      }
  }
}

std::string ProjectCanvas::warnTextAt(Vec2 pos, ui::IRect* box) const {
  if (!scene() || !rect().contains(pos)) return {};
  warnMarks(warnScratch_, tree() ? tree()->scale() : 1.0f);
  const ProjectPatch& pp = view_.patch();
  // (the newest drawn wins where two overlap; a few px of slack round the small box)
  const int32_t slack = static_cast<int32_t>(std::round(2.0f * (tree() ? tree()->scale() : 1.0f)));
  for (size_t j = warnScratch_.size(); j-- > 0;) {
    const WarnMark& m = warnScratch_[j];
    const ui::IRect r{m.box.x - slack, m.box.y - slack, m.box.w + 2 * slack, m.box.h + 2 * slack};
    if (!r.contains(pos)) continue;
    const Node& n = pp.nodes[m.node];
    const std::vector<Port>& ports = m.input ? n.inputs : n.outputs;
    const Port& q = ports[m.port];
    const std::string port = q.label.empty() ? q.name : q.label;
    std::string text;
    switch (m.kind) {
      case WarnMark::Kind::DeadEnd:
        text = "Dead end";
        if (!port.empty()) text += " (" + port + ")";
        text += ": " + std::string((n.kind == NodeKind::Terminal ? !m.input : m.input) ? kDeadEndInputText : kDeadEndOutputText);
        break;
      case WarnMark::Kind::NotesRefused: text = "No note signal" + (port.empty() ? std::string() : " (" + port + ")") + ": " + std::string(doc::kNotesRefusal); break;
      case WarnMark::Kind::Refused: {
        for (const Edge& e : pp.edges)
          if (e.to == m.node && e.toPort == m.port && e.typeError && e.wire.valid())
            if (const std::string* why = view_.context().wireError(e.wire)) {
              text = n.title + ": input not played \xE2\x80\x94 " + *why;
              break;
            }
        if (text.empty()) text = n.title + ": input not played (its cable was refused)";
        break;
      }
    }
    if (box != nullptr) *box = m.box;
    return wrapTip(text);
  }
  return {};
}

void ProjectCanvas::hideWarnTip() {
  if (warnTip_.empty()) return;
  ui::OverlayLayer* layer = ui::OverlayLayer::of(*this);
  if (layer != nullptr && layer->tooltipVisible() && layer->tooltipText() == warnTip_) layer->hideTooltip();  // (only ours)
  warnTip_.clear();
}

void ProjectCanvas::hoverWarnMark(const ui::PointerEvent& e) {
  if (e.type == ui::PointerType::Leave || e.type == ui::PointerType::Down || e.type == ui::PointerType::Wheel || drag_ != Drag::None) {
    hideWarnTip();
    return;
  }
  if (e.type != ui::PointerType::Move) return;
  ui::IRect box;
  std::string text = warnTextAt(e.pos, &box);
  ui::OverlayLayer* layer = ui::OverlayLayer::of(*this);
  // (the overlay hides every tooltip on a press anywhere: ours is shown only while the overlay still shows it)
  const bool shown = !warnTip_.empty() && layer != nullptr && layer->tooltipVisible() && layer->tooltipText() == warnTip_;
  if (shown && text == warnTip_) return;
  hideWarnTip();
  if (text.empty() || layer == nullptr) return;
  layer->showTooltipAbove(text, box);
  warnTip_ = std::move(text);
}

ui::InfoText ProjectCanvas::info() const {
  if (drag_ == Drag::Cut)  // bug-wire-cut
    return {"Cut cable",
            "Click an input, a param pin or a control: the half from the old output connects there. Click an output: the half "
            "into the old input connects from it. Either order. Empty canvas (or a right click) lets go of what still hangs; "
            "Esc puts the cable back. One undo step."};
  if (drag_ == Drag::MoveDevice && drop_.valid())  // CD.1
    return {drop_.edge != kNone ? "Into the cable" : drop_.at.kind == doc::ops::SeriesPlace::Kind::Before ? "Before this block" : "After this block",
            "Released here it is wired into the signal path; where it was, the path closes. Hold Ctrl to only move it, Esc cancels."};
  if (drag_ == Drag::Resize || (drag_ == Drag::None && resizeHeld() && resizableAt(pointer_) != kNone)) {  // TX.resize
    const ProjectPatch& pp = view_.patch();
    const uint32_t at = drag_ == Drag::Resize ? (resizeTrack_.valid() ? kNone : pp.nodeOf(resizeDevice_)) : resizableAt(pointer_);
    if (at != kNone && at < pp.nodes.size() && pp.nodes[at].group && pp.nodes[at].groupOpen)  // TX.group-resize
      return {"Resize group",
              "S-drag on the group's frame scales it and everything in it (0.05x to 3x; Shift: steps of 25 %): its blocks, "
              "their places and their cables in proportion. S + double-click (or Reset Size in its menu) gives it its own "
              "size. Esc cancels the drag."};
    return {"Resize block",
            "S-drag scales the block (0.05x to 3x; Shift: steps of 25 %); everything on it in proportion, the blocks after it "
            "make room. S + double-click (or Reset Size in its menu) gives it its own size. On an opened group's frame: the "
            "group and everything in it. Esc cancels the drag."};
  }
  if (const SpreadHit sh = drag_ == Drag::None ? spreadButtonAt(pointer_) : SpreadHit{}; sh.valid()) {  // FD.12
    switch (sh.button) {
      case SpreadButton::Tool:
        return {"Spread tool",
                "Click: turns the tool on / off. While lit, a drag on one of the module's knobs sets that control's SPREAD "
                "instead of its value: a range around All over which the lanes are placed (up: wider, down: narrower; Ctrl: "
                "only the end nearest the pointer; Shift: fine). The range moves with All. Click again or Esc: done."};
      case SpreadButton::Even:
        return {"Even spread", "Click: the lanes evenly from the range's low end to its high end (the control last spread; one undo step)."};
      case SpreadButton::Random:
        return {"Random spread",
                "Click: each lane at a random place in the range, the same each time (Re-roll for others; the control last "
                "spread; one undo step)."};
      case SpreadButton::Scatter:
        return {"Scatter spread",
                "Click: the lanes in order through the range, kept off simple ratios of each other, for delay times (the "
                "control last spread; one undo step)."};
      case SpreadButton::Clear:
        return {"Clear spread",
                "Click: removes the spread of the control last spread (none: of every control). Shift+click: of every "
                "control of the module. One undo step."};
      case SpreadButton::Reroll: return {"Re-roll", "Click: new random places for the lanes (the next seed; one undo step)."};
    }
  }
  if (const LaneTabHit dot = drag_ == Drag::None ? laneTabAt(pointer_) : LaneTabHit{}; dot.valid()) {  // FD.5, FD.10, FD.11
    const Node& n = view_.patch().nodes[dot.node];
    const std::optional<ViewContext::LaneTab> tab = view_.context().laneTab();
    if (dot.lane == kAllTab)
      return {std::string("All lanes") + (tab && tab->module == n.device ? "" : " (shown)"),
              "The master page: the module's controls show and edit All, and every lane moves with it (a lane keeps its "
              "offset from All). Click, Esc or a click on empty canvas: back here. Right-click: Reset All Lanes."};
    const bool off = (n.lanesOff >> dot.lane & 1u) != 0, own = (n.laneOffsets >> dot.lane & 1u) != 0;
    const bool selected = tab && tab->module == n.device && tab->lane == dot.lane;
    std::string title = "Lane " + std::to_string(dot.lane + 1) + (off ? ": passes" : ": processed");
    if (own) title += ", own values";
    if (selected) title += " (shown)";
    return {title,
            "Click: this lane's page — the module's controls show and edit this lane (an edit gives it its own offset from "
            "All; All still moves it). All, Esc or a click on empty canvas: back to the master page. Double-click: this "
            "lane on / off (off: it passes through untouched and costs nothing). Right-click: Reset Lane, Copy Lane to All, "
            "Reset All Lanes."};
  }
  if (const uint32_t pg = drag_ == Drag::None ? lanePageAt(pointer_) : kNone; pg != kNone) {  // FD.13
    infoTitle_ = view_.patch().nodes[pg].title + ": lane page";
    return {infoTitle_,
            "The module on its lane cable, its page of controls: drag to move the module, click to select it. The tabs "
            "above pick the page — All or one lane; the column at its left spreads a knob over the lanes."};
  }
  if (drag_ == Drag::None && presetSlotAt(pointer_).valid())  // PS.1
    return {"Preset",
            "The preset this module has (* : changed since). Click for the built-in ones and yours: Up / Down puts one in place "
            "while it plays, Enter keeps it, Esc puts back what was there. Cables and automation stay."};
  if (const uint32_t bp = drag_ == Drag::None ? bypassAt(pointer_) : kNone; bp != kNone) {  // BP.1
    const Node& n = view_.patch().nodes[bp];
    infoTitle_ = std::string("Bypass (") + (n.active ? "on" : "off") + ")";
    return {infoTitle_,
            "Click: switches the module off (bypassed: its main input passes to its main output where both carry the same "
            "signal; every other output gives its default; nothing of it runs) or on again. On a selected module: every "
            "selected one. One undo step (0 does the same for the selection)."};
  }
  if (ui::InfoText chain = chainButtonInfo(); !chain.empty()) return chain;  // SV.2
  if (drag_ == Drag::Stretch || (drag_ == Drag::None && stretchEdgeAt(pointer_) != kNone))  // DT.3
    return {"Stretch module",
            "Drag the edge to widen the module (its height stays): a longer slider, more markings and labels. One undo step; "
            "Esc cancels the drag."};
  // FD.9: a block with a refused input (Port::refused) says why, over the pin and anywhere on the block that is not a
  // control of its face (a control keeps its own text; the panel's general text gives way): the cut cable's reason.
  auto refusal = [&]() -> ui::InfoText {
    if (drag_ != Drag::None || !view_.context().anyWireErrors()) return {};
    const ProjectPatch& pp = view_.patch();
    uint32_t at = kNone;
    if (const PinHit p = pinAt(pointer_); p.valid() && p.input) at = p.node;
    else at = nodeAt(pointer_);
    if (at != kNone && at < pp.nodes.size() && std::any_of(pp.nodes[at].inputs.begin(), pp.nodes[at].inputs.end(), [](const Port& q) { return q.refused; }))
      for (const Edge& e : pp.edges)
        if (e.to == at && e.typeError && e.wire.valid())
          if (const std::string* why = view_.context().wireError(e.wire)) {
            infoTitle_ = pp.nodes[at].title + ": input not played";
            return {infoTitle_, *why};
          }
    return {};
  };
  // SW.U3: a module's port — its block's main pin, or a jack on its panel (the pin is the jack) — says what it carries
  // (doc::portHelp / jackHelp), over the panel's own text. A dead-end or refused port keeps its own explanation (below).
  if (const PinHit p = drag_ == Drag::None ? pinAt(pointer_) : PinHit{}; p.valid() && view_.context().doc() != nullptr) {
    const ProjectPatch& pp = view_.patch();
    const Node& n = pp.nodes[p.node];
    const std::vector<Port>& ports = p.input ? n.inputs : n.outputs;
    const doc::Device* g = n.kind == NodeKind::Device && n.group ? doc::findDevice(*view_.context().doc(), n.device).device : nullptr;
    if (g != nullptr && !g->module.empty() && p.port < ports.size() && !ports[p.port].deadEnd && !ports[p.port].refused) {
      const Port& q = ports[p.port];
      std::string key;
      std::string_view help;
      if (q.jack && g->hasPanel()) {
        for (const doc::PanelElement& e : g->panel->elements)
          if (e.kind == "jack" && e.binding(0) != nullptr && e.id == q.jackElement) {
            key = doc::jackKey(*view_.context().doc(), *g, *e.binding(0));
            help = doc::jackHelp(*view_.context().doc(), *g, *e.binding(0));
            break;
          }
      } else if (p.input ? static_cast<int32_t>(p.port) == std::max(n.mainIn, 0) : p.port == 0) {
        key = p.input ? "In" : "Out";
        help = doc::portHelp(g->module, key);
      }
      if (!help.empty()) {
        infoTitle_ = n.title + (p.input ? " \xC2\xB7 input " : " \xC2\xB7 output ") + key;
        infoBody_ = std::string(help) + (p.input ? ". Drop a cable here to feed it." : ". Drag from it for a cable to an input or a control.");
        return {infoTitle_, infoBody_};
      }
    }
  }
  if (ui::InfoText t; faceInfo(t)) {  // TMM.4
    if (t.title == "Group panel")
      if (ui::InfoText r = refusal(); !r.empty()) return r;
    return t;
  }
  const ProjectPatchView::Readout& ro = view_.readout();
  if (ro.edge != kNone) {
    // TX.node-menu-fix1: what the keys do on this cable (the hover halo shows which one).
    if (!cuttableEdge(ro.edge)) {
      const ProjectPatch& pp = view_.patch();
      const bool wire = ro.edge < pp.edges.size() && pp.edges[ro.edge].wire.valid() && pp.edges[ro.edge].kind != EdgeKind::Route &&
                        pp.edges[ro.edge].kind != EdgeKind::Send;
      if (!wire) return {ro.title, ro.value};
      infoTitle_ = ro.value + "  ·  X cuts it (its two halves on the pointer, to re-plug).";
      return {ro.title, infoTitle_};
    }
    infoTitle_ = ro.value +
                 "  ·  X cuts it (its two halves on the pointer, to re-plug), Z inserts a VCA at x1, Tab inserts a node, a block "
                 "dragged onto it goes into it.";
    return {ro.title, infoTitle_};
  }
  // TL.1: a lane's edges — its cables' ends, its port chips (a MIDI lane's notes and note outputs), its bottom edge.
  if (const LaneEdgeHit h = laneEdgeAt(pointer_); h.kind != LaneEdgeHit::Kind::None && drag_ == Drag::None) {
    const ProjectPatch& pp = view_.patch();
    const Band& b = pp.bands[h.band];
    if (h.kind == LaneEdgeHit::Kind::Bottom)
      return {b.name + " lane", "Drag the lane's bottom edge to change its height (saved with the project)."};
    if (h.kind == LaneEdgeHit::Kind::SubBottom)
      return {b.name + " automation lane", "Drag its bottom edge to change its height (the arrangement's lane: the same height)."};
    const Node& n = pp.nodes[b.source];
    infoTitle_ = b.name + (b.kind == doc::TrackKind::Midi ? " notes" : " audio");
    const uint32_t port = h.kind == LaneEdgeHit::Kind::Tap ? pp.edges[h.edge].fromPort : h.port;
    if (port > 0 && port < n.outputs.size())
      if (const doc::NoteOutput* o = doc::findNoteOutput(n.outputs[port].name)) infoTitle_ += ": " + std::string(o->label);
    if (h.kind == LaneEdgeHit::Kind::Tap)
      return {infoTitle_, "Where this cable leaves the track's lane: drag it along the lane's top edge to move it (one undo step); "
                          "double-click puts it back at the lane's left end."};
    if (b.kind == doc::TrackKind::Midi)
      return {infoTitle_,
              "The track's note source: its lane, in Hz. Drag up from the lane's top edge for a cable of its notes (into an "
              "instrument's or a module's input), from a chip for a note output (Hz, gate, velocity: per voice, onto any "
              "parameter); the cable leaves the lane where it was drawn from."};
    return {infoTitle_, "The track's audio: drag up from the lane's top edge for a cable of its clips' audio."};
  }
  // BR.K: a group's dead-end port (Port::deadEnd) says why it is marked.
  if (const PinHit p = pinAt(pointer_); p.valid() && drag_ == Drag::None) {
    const ProjectPatch& pp = view_.patch();
    const Node& n = pp.nodes[p.node];
    const std::vector<Port>& ports = p.input ? n.inputs : n.outputs;
    if (p.port < ports.size() && ports[p.port].deadEnd)
      return {"Dead end", (n.kind == NodeKind::Terminal ? !p.input : p.input) ? kDeadEndInputText : kDeadEndOutputText};
    if (p.input && p.port < ports.size() && ports[p.port].notesRefused)  // BR20.A
      return {"No note signal", doc::kNotesRefusal};
  }
  if (ui::InfoText t = refusal(); !t.empty()) return t;
  // PB.4: a plugin block (its pins; the whole block where faces are not drawn) says what it is, not "Subcircuit".
  if (const circuit::CanvasHit& h = hovered(); h.kind == circuit::CanvasHit::Kind::Node || h.kind == circuit::CanvasHit::Kind::Pin) {
    const circuit::CircuitScene* sc = scene().get();
    const uint32_t sn = h.kind == circuit::CanvasHit::Kind::Pin ? (sc != nullptr && h.index < sc->pins.size() ? sc->pins[h.index].node : kNone) : h.index;
    const ProjectScene& ps = view_.scene();
    const uint32_t mn = sn < ps.modelNode.size() ? ps.modelNode[sn] : kNone;
    const ProjectPatch& pp = view_.patch();
    if (mn < pp.nodes.size() && pp.nodes[mn].kind == NodeKind::Device && view_.context().doc() != nullptr)
      if (const doc::Device* d = doc::findDevice(*view_.context().doc(), pp.nodes[mn].device).device; d != nullptr && doc::isPluginDevice(*d)) {
        pluginBlockInfo(view_.context(), *d, infoTitle_, infoBody_);
        if (h.kind == circuit::CanvasHit::Kind::Pin && sc != nullptr) {
          const circuit::ScenePin& pin = sc->pins[h.index];
          infoBody_ += std::string(pin.input ? " Input " : " Output ") +
                       (pin.label != UINT32_MAX ? sc->strings[pin.label] : std::to_string(pin.port)) + ".";
        }
        return {infoTitle_, infoBody_};
      }
  }
  if (hovered().kind != circuit::CanvasHit::Kind::None) return CircuitCanvas::info();  // the node, pin or wire under the pointer
  return {"Project Patch",
          "The whole project as one circuit. Drag an export, or a note output from a track's lane (Hz, gate, velocity), onto a "
          "device to wire it into a parameter, a mixer's output onto a group, return "
          "or the master to route it; double-click a band to open it (its devices opened to their atoms); a group opens from its "
          "menu (Open Group), its title strip's double-click closes it. Click a track's name to select it (Shift: all up to it, "
          "Ctrl: one more or less). Every band ends in its track's lane (the arrangement's time: "
          "Ctrl+wheel over it zooms, Shift+wheel scrolls; the ruler on top locates); double-click a clip to edit it; a lane "
          "edits its track as the arrangement does (a click: the insert and start marker; drag: a time selection, "
          "Ctrl+Shift+M: a MIDI clip there, a clip's title moves it, Alt copies, its edges trim; A: automation). "
          "Ctrl+G groups the selected blocks into a capsule (Ctrl+Shift+G ungroups; inside a capsule it nests). "
          "Ctrl+C copies the selected blocks, Ctrl+V pastes them at the pointer. "
          "Drag a block onto another to put it before (left half) or after it (right half), or onto a cable to put it in; "
          "Ctrl+drag only moves it. "
          "Ctrl+W returns to the arrangement."};
}


// ---- TL.1: the lanes' edges, the fold triangle, the ruler -----------------------------------------------------------

LaneRect ProjectCanvas::foldButtonRect(const Band& b) noexcept {
  if (const LaneRect t = bandTitleRect(b); b.folded) return {t.x0 + 5.0f, t.y0 + 4.0f, t.x0 + 17.0f, t.y0 + 16.0f};  // CI.1
  return {b.x0 + 5.0f, b.y + 4.0f, b.x0 + 17.0f, b.y + 16.0f};
}

LaneRect ProjectCanvas::subLaneButtonRect(const Band& b) noexcept {
  if (const LaneRect t = bandTitleRect(b); b.folded) return {t.x0 + 19.0f, t.y0 + 4.0f, t.x0 + 31.0f, t.y0 + 16.0f};  // CI.1
  return {b.x0 + 19.0f, b.y + 4.0f, b.x0 + 31.0f, b.y + 16.0f};
}

// Esc / capture lost during a lane resize: the height at the press (the lane's, or TL.2 a sub-lane's).
void ProjectCanvas::restoreLaneSize() {
  if (laneSub_) view_.setSubLaneHeight(laneTrack_, *laneSub_, laneH0_);
  else view_.setLaneHeight(laneTrack_, laneH0_);
  laneSub_.reset();
}

LaneRect ProjectCanvas::lanePortChip(uint32_t band, uint32_t port) const {
  const ProjectPatch& pp = view_.patch();
  return band < pp.bands.size() ? project_patch::lanePortChip(pp, pp.bands[band], port) : LaneRect{};
}

ProjectCanvas::LaneEdgeHit ProjectCanvas::laneEdgeAt(Vec2 d) const {
  LaneEdgeHit h;
  const ProjectPatch& pp = view_.patch();
  if (pp.scoped || view_.embedded() || !scene()) return h;
  const float us = tree() ? tree()->scale() : 1.0f;
  const float tol = kLaneEdgePx * us;
  const bool chips = kLaneChipH * deviceScale() >= 9.0f * us;  // readable: drawn (paintLanePorts) and hit
  // TL.2: an automation sub-lane's bottom edge (its resize).
  const auto subs = view_.subLanes();
  for (uint32_t i = 0; i < subs.size(); ++i) {
    if (bandLifted(subs[i].band)) continue;
    const Rect r = view_.subLaneDevice(i);
    if (d.x >= r.x0 && d.x <= r.x1 && d.y >= r.y1 - 1.0f && d.y <= r.y1 + tol) {
      h.kind = LaneEdgeHit::Kind::SubBottom;
      h.band = subs[i].band;
      h.sub = i;
      return h;
    }
  }
  for (uint32_t bi = 0; bi < pp.bands.size(); ++bi) {
    const Band& b = pp.bands[bi];
    if (b.laneH <= 0.0f || bandLifted(bi)) continue;
    const Rect r = laneStripDevice(*this, pp, b);
    if (d.x < r.x0 || d.x > r.x1) continue;
    if (d.y >= r.y1 - 1.0f && d.y <= r.y1 + tol) {
      h.kind = LaneEdgeHit::Kind::Bottom;
      h.band = bi;
      return h;
    }
    const uint32_t src = b.source;
    if (b.folded) continue;  // CI.1: a track's lane, no circuit to cable into
    if (src == kNone || pp.nodes[src].kind != NodeKind::Lane) continue;  // a Σ's lane: its signal leaves the Σ
    // A cable's end first (its plug may sit on a chip), then the chips, then the rest of the top edge.
    const bool onTop = d.y >= r.y0 - tol && d.y <= r.y0 + 2.0f * us;
    if (onTop) {
      float best = 1.5f * tol;
      for (uint32_t k = 0; k < pp.edges.size(); ++k) {
        const Edge& e = pp.edges[k];
        if (e.from != src || e.points.size() < 2 || e.drawnTo != kNone) continue;  // BR.input-port: into the socket
        const float dx = std::fabs(toDevice({e.tapX, b.laneY}).x - d.x);
        if (dx <= best) {
          best = dx;
          h.kind = LaneEdgeHit::Kind::Tap;
          h.band = bi;
          h.edge = k;
          h.x = e.tapX;
        }
      }
      if (h.kind == LaneEdgeHit::Kind::Tap) return h;
    }
    if (chips)
      for (uint32_t port = 0; port < pp.nodes[src].outputs.size(); ++port) {
        const LaneRect c = lanePortChip(bi, port);
        if (!(c.x1 > c.x0)) continue;
        const Rect cr = deviceRect(c.x0, c.y0, c.x1 - c.x0, c.y1 - c.y0);
        if (d.x >= cr.x0 && d.x <= cr.x1 && d.y >= cr.y0 && d.y <= cr.y1) {
          h.kind = LaneEdgeHit::Kind::Port;
          h.band = bi;
          h.port = port;
          h.x = (c.x0 + c.x1) * 0.5f;
          return h;
        }
      }
    if (!onTop) continue;
    h.kind = LaneEdgeHit::Kind::Top;
    h.band = bi;
    h.port = 0;
    h.x = std::clamp(toWorld(d).x, pp.laneX0 + 4.0f, std::max(pp.laneX0 + 4.0f, pp.laneX1 - 4.0f));
    return h;
  }
  return h;
}

// TL.1: a MIDI lane's port chips at its top left (notes, Hz, gate, vel: drag one up for a cable of that output), and
// the sockets where its cables leave the top edge.
void ProjectCanvas::paintLanePorts(ui::PaintContext& ctx) {
  const ProjectPatch& pp = view_.patch();
  if (pp.scoped || view_.embedded() || ctx.res.theme == nullptr) return;
  const ui::Theme& th = *ctx.res.theme;
  const float us = ctx.scale.factor;
  const ui::IRect clip = ui::intersect(ctx.clip, rect());
  const bool fonts = ctx.res.uiFonts != nullptr && ctx.res.text != nullptr;
  const bool chips = fonts && kLaneChipH * deviceScale() >= 9.0f * us;
  ui::DrawList& dl = ctx.dl;
  const LaneEdgeHit hover = drag_ == Drag::None ? laneEdgeAt(pointer_) : LaneEdgeHit{};
  const Rgba notes = th.circuit.wireNotes;
  if (chips)
    for (uint32_t bi = 0; bi < pp.bands.size(); ++bi) {
      const Band& b = pp.bands[bi];
      if (b.kind != doc::TrackKind::Midi || b.laneH <= 0.0f || b.source == kNone || bandLifted(bi)) continue;
      const float dy = bandNow(bi).y1 - (b.y + b.h);
      for (uint32_t port = 0; port < pp.nodes[b.source].outputs.size(); ++port) {
        const LaneRect c = lanePortChip(bi, port);
        if (!(c.x1 > c.x0)) continue;
        const Rect cr = snapRect(deviceRect(c.x0, c.y0 + dy, c.x1 - c.x0, c.y1 - c.y0));
        if (!overlaps(cr, clip)) continue;
        const bool hot = hover.kind == LaneEdgeHit::Kind::Port && hover.band == bi && hover.port == port;
        dl.addRoundedRectFilled(cr, 2.0f * us, ui::lerp(th.circuit.background, notes, hot ? 0.45f : 0.22f));
        dl.addRoundedRectStroke(cr, 2.0f * us, ui::mulAlpha(notes, hot ? 1.0f : 0.7f), std::max(1.0f, std::round(us)));
        paint::text(ctx, ctx.res.uiFonts->small, toIRect(cr), kLanePortLabels[port], th.circuit.symbolText, ui::TextAlign::Center);
      }
    }
  // RT.3: an audio lane's Audio In terminal: "Audio In" (its socket's ring at its left edge: the scene's pin) and its
  // source's chip (Ext. In 1/2 / No Input; nothing while a cable is drawn into it).
  if (chips)
    for (uint32_t bi = 0; bi < pp.bands.size(); ++bi) {
      const Band& b = pp.bands[bi];
      if (b.audioIn == kNone || bandLifted(bi) || pp.nodes[b.audioIn].folded) continue;
      const Node& n = pp.nodes[b.audioIn];
      const float dy = bandNow(bi).y1 - (b.y + b.h);
      const Rect cr = snapRect(deviceRect(n.x + kAudioInRing, n.y + dy, n.w - kAudioInRing, n.h));
      if (!overlaps(cr, clip)) continue;
      const bool hot = drag_ == Drag::None && audioInAt(pointer_) == b.audioIn;
      const Rgba audio = th.circuit.wireAudio;
      dl.addRoundedRectFilled(cr, 2.0f * us, ui::lerp(th.circuit.background, audio, hot ? 0.40f : 0.20f));
      dl.addRoundedRectStroke(cr, 2.0f * us, ui::mulAlpha(audio, hot ? 1.0f : 0.7f), std::max(1.0f, std::round(us)));
      const std::string& source = n.inputs[0].label;
      const float labelW = std::round(audioInLabelW() * deviceScale());
      const Rect lr{cr.x0, cr.y0, source.empty() ? cr.x1 : std::min(cr.x1, cr.x0 + labelW), cr.y1};
      paint::text(ctx, ctx.res.uiFonts->small, toIRect(lr), kAudioInLabel, th.circuit.symbolText, ui::TextAlign::Center);
      if (!source.empty() && lr.x1 + 2.0f * us < cr.x1) {
        const float inset = std::max(1.0f, std::round(2.0f * us));
        const Rect sr{lr.x1, cr.y0 + inset, cr.x1 - inset, cr.y1 - inset};
        dl.addRoundedRectFilled(sr, 2.0f * us, ui::lerp(th.circuit.background, audio, 0.45f));
        paint::text(ctx, ctx.res.uiFonts->small, toIRect(sr), source, th.circuit.symbolText, ui::TextAlign::Center);
      }
    }
  // The sockets: a short notch on the edge where each lane cable leaves it (the cable's plug sits there). One pass.
  const float t = std::max(2.0f, std::round(2.0f * us));
  for (uint32_t k = 0; k < pp.edges.size(); ++k) {
    const Edge& e = pp.edges[k];
    const Node& a = pp.nodes[e.from];
    if (a.kind != NodeKind::Lane || e.points.size() < 2 || a.band >= pp.bands.size() || bandLifted(a.band)) continue;
    if (e.drawnTo != kNone) continue;  // BR.input-port: it leaves the lane's left end, into the band's input socket
    const Band& b = pp.bands[a.band];
    const float y = std::round(toDevice({0.0f, b.laneY + (bandNow(a.band).y1 - (b.y + b.h))}).y);
    const float x = std::round(toDevice({e.tapX, 0.0f}).x);
    if (x < static_cast<float>(clip.x) - 8.0f || x > static_cast<float>(clip.right()) + 8.0f || y < static_cast<float>(clip.y) - 8.0f ||
        y > static_cast<float>(clip.bottom()) + 8.0f)
      continue;
    const bool hot = (hover.kind == LaneEdgeHit::Kind::Tap && hover.edge == k) || (drag_ == Drag::Tap && e.wire == tapWire_);
    const float w = (hot ? 5.0f : 3.0f) * us;
    dl.addRectFilled({x - w, y - t, x + w, y + t}, hot ? th.circuit.selected : b.kind == doc::TrackKind::Midi ? notes : th.circuit.wireAudio);
  }
}

bool ProjectCanvas::laneEdgePointer(const ui::PointerEvent& e) {
  ProjectPatchView& v = view_;
  const ProjectPatch& pp = v.patch();
  const float us = tree() ? tree()->scale() : 1.0f;
  if (drag_ == Drag::LaneSize) {
    if (e.type == ui::PointerType::Move) {
      last_ = e.pos;
      const float h = laneH0_ + (e.pos.y - press_.y) / std::max(deviceScale(), 1e-6f);
      if (laneSub_) v.setSubLaneHeight(laneTrack_, *laneSub_, h);  // TL.2: an automation sub-lane
      else v.setLaneHeight(laneTrack_, h);
    } else if (e.type == ui::PointerType::Up) {
      drag_ = Drag::None;
      laneTrack_ = {};
      laneSub_.reset();
      markDirty();
    }
    return true;
  }
  if (drag_ == Drag::Tap) {
    if (e.type == ui::PointerType::Move) {
      last_ = e.pos;
      if (!tapMoved_ && std::fabs(e.pos.x - press_.x) >= drag::kClickSlop * us) {
        tapMoved_ = true;
        v.beginTapDrag();
      }
      if (tapMoved_) {
        tapX_ = toWorld(e.pos).x;
        (void)v.setCableTap(tapWire_, tapX_);  // shown at once (the lowering kept); one undo step at the release
      }
      markDirty();
    } else if (e.type == ui::PointerType::Up) {
      if (tapMoved_) v.endTapDrag(true);
      drag_ = Drag::None;
      tapMoved_ = false;
      tapWire_ = {};
      markDirty();
    }
    return true;
  }
  if (e.type == ui::PointerType::Wheel) {
    // Over a lane (as over the arrangement's): Ctrl+wheel zooms time about the pointer, Shift+wheel or a sideways wheel
    // scrolls it; the plain wheel pans the canvas.
    if (drag_ != Drag::None || v.laneAt(e.pos) == kNone) return false;
    if (e.mods & ui::mod::kCtrl) {
      v.zoomLanes(static_cast<double>(e.wheel.y), v.laneAnchor(e.pos));
      return true;
    }
    if ((e.mods & ui::mod::kShift) || e.wheel.x != 0.0f) {
      const float notches = e.wheel.x != 0.0f ? e.wheel.x : -e.wheel.y;
      v.scrollLanes(static_cast<double>(notches));
      return true;
    }
    return false;
  }
  if (e.type == ui::PointerType::Move && drag_ == Drag::None) {
    const LaneEdgeHit h = laneEdgeAt(e.pos);
    if (h.kind != laneHoverKind_ || h.band != laneHoverBand_ || h.edge != laneHoverEdge_ || h.port != laneHoverPort_) {
      laneHoverKind_ = h.kind, laneHoverBand_ = h.band, laneHoverEdge_ = h.edge, laneHoverPort_ = h.port;
      markDirty();     // the chips' and sockets' hover
      infoChanged();   // the info view names the lane part under the pointer
    }
    return false;
  }
  if (e.type != ui::PointerType::Down || drag_ != Drag::None || e.button != ui::PointerButton::Left || (e.mods & ui::mod::kAlt) ||
      v.embedded() || pp.scoped)
    return false;
  // The fold triangle in a band's title strip; TL.2: the automation toggle after it.
  if (const uint32_t b = bandAt(e.pos); b != kNone && metrics::kTitle * deviceScale() >= 8.0f) {
    const LaneRect fr = ProjectCanvas::foldButtonRect(pp.bands[b]);
    graph::Point2 w = toWorld(e.pos);
    if (pp.bands[b].folded) w.x -= columnDx_;  // CI.2: its header where it is drawn
    if (w.x >= fr.x0 && w.x <= fr.x1 && w.y >= fr.y0 && w.y <= fr.y1) {
      if (tree()) tree()->setFocus(this);
      v.setBandFolded(pp.bands[b].track, !pp.bands[b].folded);
      return true;
    }
    const LaneRect ar = ProjectCanvas::subLaneButtonRect(pp.bands[b]);
    if (v.laneSurface() != nullptr && pp.bands[b].laneH > 0.0f && w.x >= ar.x0 && w.x <= ar.x1 && w.y >= ar.y0 && w.y <= ar.y1) {
      if (tree()) tree()->setFocus(this);
      const doc::TrackId t = pp.bands[b].track;
      v.showSubLanes(t, !v.subLanesShown(t));
      return true;
    }
  }
  // CI.2: a track's header in the column: a click selects the track and folds / unfolds its band, a drag moves it (the
  // second press of a double click only holds it: the first one's click has unfolded it).
  if (const uint32_t cb = columnBandAt(e.pos); cb != kNone) {
    if (nodeAt(e.pos) != kNone || pinAt(e.pos).valid()) return false;  // its mixer
    if (tree()) tree()->setFocus(this);
    laneFocus_ = false;
    press_ = last_ = e.pos;
    drag_ = Drag::Nudge;
    dragBand_ = cb;
    dragNode_ = kNone;
    dragDevices_.clear();
    headerClick_ = e.clickCount < 2;
    headerMods_ = headerClick_ ? std::optional<ui::Mods>(e.mods) : std::nullopt;
    return true;
  }
  // TL.5: an automation sub-lane's pin (pins / unpins its parameter).
  for (size_t i = 0; i < v.subLanes().size(); ++i)
    if (const std::optional<Rect> pin = v.subLanePinDevice(i); pin && e.pos.x >= pin->x0 && e.pos.x < pin->x1 && e.pos.y >= pin->y0 && e.pos.y < pin->y1) {
      if (tree()) tree()->setFocus(this);
      (void)v.toggleSubLanePin(i);
      return true;
    }
  const LaneEdgeHit h = laneEdgeAt(e.pos);
  if (h.kind == LaneEdgeHit::Kind::None) return false;
  if (tree()) tree()->setFocus(this);
  laneFocus_ = false;
  press_ = last_ = e.pos;
  const Band& band = pp.bands[h.band];
  switch (h.kind) {
    case LaneEdgeHit::Kind::Bottom:
      drag_ = Drag::LaneSize;
      laneTrack_ = band.track;
      laneSub_.reset();
      laneH0_ = band.laneH;
      return true;
    case LaneEdgeHit::Kind::SubBottom:  // TL.2: an automation sub-lane's height (the arrangement's lane height)
      drag_ = Drag::LaneSize;
      laneTrack_ = band.track;
      laneSub_ = v.subLanes()[h.sub].param;
      laneH0_ = v.subLanes()[h.sub].h;
      return true;
    case LaneEdgeHit::Kind::Tap:
      if (e.clickCount >= 2) {  // back to the default (TL.7: the lane's left end)
        (void)v.setCableTap(pp.edges[h.edge].wire, std::nullopt);
        return true;
      }
      drag_ = Drag::Tap;
      tapWire_ = pp.edges[h.edge].wire;
      tapX_ = h.x;
      tapMoved_ = false;
      markDirty();
      return true;
    case LaneEdgeHit::Kind::Port:
    case LaneEdgeHit::Kind::Top:
      // A new cable from the lane's edge (from where it was drawn up): the old Notes node's outputs.
      drag_ = Drag::Wire;
      from_ = {band.source, h.port, false};
      laneStart_ = graph::Point2{h.x, band.laneY};
      v.pendingTap_ = ProjectPatchView::PendingTap{band.track, h.x};
      wireCursor_ = ui::Cursor::Crosshair;
      hoverClash_ = doc::WireClash::None;
      updateLoose(e.pos);
      markDirty();
      return true;
    case LaneEdgeHit::Kind::None: break;
  }
  return false;
}

// TL.4: the band whose lane's ruler strip is under device point `d` (below the top edge's grab: the cable taps win).
uint32_t ProjectCanvas::laneRulerAt(Vec2 d) const {
  const ProjectPatch& pp = view_.patch();
  if (pp.scoped || view_.embedded() || view_.laneRuler() == nullptr) return kNone;
  const float us = tree() ? tree()->scale() : 1.0f;
  for (uint32_t bi = 0; bi < pp.bands.size(); ++bi) {
    const Band& b = pp.bands[bi];
    if (b.laneH <= 0.0f || bandLifted(bi)) continue;
    const Rect r = laneRulerDevice(*this, pp, b);
    if (d.x >= r.x0 && d.x < r.x1 && d.y > r.y0 + 2.0f * us && d.y < r.y1) return bi;
  }
  return kNone;
}

bool ProjectCanvas::laneRulerPointer(const ui::PointerEvent& e) {
  ui::Widget* ruler = view_.laneRuler();
  if (ruler == nullptr) return false;
  if (drag_ == Drag::LaneRuler) {  // the press's gesture: its moves zoom / scroll, its release (a click) locates
    if (e.type == ui::PointerType::Wheel) return false;
    (void)project_patch::laneRulerPointer(*ruler, e, laneRulerStrip_);
    if (e.type == ui::PointerType::Up) {
      drag_ = Drag::None;
      laneRulerStrip_ = {};
    }
    return true;
  }
  if (e.type != ui::PointerType::Down || drag_ != Drag::None || e.button != ui::PointerButton::Left || (e.mods & ui::mod::kAlt))
    return false;
  const uint32_t b = laneRulerAt(e.pos);
  if (b == kNone) return false;
  const ProjectPatch& pp = view_.patch();
  const ui::IRect strip = ui::intersect(toIRect(laneRulerDevice(*this, pp, pp.bands[b])), rect());
  laneFocus_ = false;
  if (!project_patch::laneRulerPointer(*ruler, e, strip)) return false;
  drag_ = Drag::LaneRuler;
  laneRulerStrip_ = strip;
  return true;
}

// ---- SV.1b: a block's name typed over its title -----------------------------------------------------------------------

uint32_t ProjectCanvas::blockOf(doc::DeviceId device) const noexcept {
  const uint32_t n = view_.patch().nodeOf(device);
  return n != kNone && view_.patch().nodes[n].device == device ? n : kNone;
}

bool ProjectCanvas::beginRename(doc::DeviceId device, std::function<void(const std::string&)> commit) {
  const uint32_t n = blockOf(device);
  if (n == kNone || rename_.shown()) return false;
  renameDevice_ = device;
  rename_.begin(*this, view_.patch().nodes[n].title, std::move(commit));
  return true;
}

void ProjectCanvas::renameMoved() {
  if (!rename_.shown()) return;
  invalidateArrange();
  requestFrame();  // (onFrame: the block may be gone)
}

ui::IRect ProjectCanvas::renameRect(uint32_t node) const {
  const Node& n = view_.patch().nodes[node];
  const WorldRect f = frameNow(node);
  const Rect r = deviceRect(f.x0, f.y0, f.x1 - f.x0, f.y1 - f.y0);
  const float us = tree() != nullptr ? tree()->scale() : 1.0f, s = deviceScale();
  const bool open = n.group && n.groupOpen;
  const float strip = open ? metrics::kCapsuleTitle * s : metrics::kEditorTitleH * n.scale * s;
  // A field one can type in at any zoom: over a wide block no wider than a name, over a tiny one wider than the block.
  const float h = std::clamp(strip, 18.0f * us, 24.0f * us), w = std::clamp(r.x1 - r.x0 - 12.0f * us, 110.0f * us, 260.0f * us);
  const bool left = open || n.editor || n.pluginFace;  // those titles stand at the left, a block's own in the middle
  const float pad = open ? std::min(28.0f * s, (r.y1 - r.y0) * 0.5f) : 4.0f * us;
  const float x = left ? r.x0 + pad : (r.x0 + r.x1 - w) * 0.5f, y = r.y0 + std::max(0.0f, (strip - h) * 0.5f);
  // Inside the canvas, under the time ruler: a block out of view is named all the same.
  const ui::IRect c = rect();
  const int32_t iw = std::min(c.w, static_cast<int32_t>(std::lround(w))), ih = static_cast<int32_t>(std::lround(h));
  const int32_t top = c.y + view_.rulerInset();
  const auto within = [](float v, int32_t lo, int32_t hi) {
    return static_cast<int32_t>(std::lround(std::clamp(v, static_cast<float>(lo), static_cast<float>(std::max(lo, hi)))));
  };
  return {within(x, c.x, c.right() - iw), within(y, top, c.bottom() - ih), iw, ih};
}

void ProjectCanvas::arrange(ui::LayoutPass& pass) {
  CircuitCanvas::arrange(pass);
  updateColumn();  // CI.2
  if (rename_.shown()) {
    const uint32_t n = blockOf(renameDevice_);
    rename_.place(pass, n != kNone ? renameRect(n) : ui::IRect{});
  }
  ui::Widget* ruler = view_.ruler();
  if (ruler == nullptr) return;
  // TL.1: the time ruler pinned along the canvas's top (it draws and takes presses only over the lanes' x range).
  const bool on = !view_.embedded() && !view_.patch().scoped && view_.patch().laneX1 > view_.patch().laneX0;
  if (ruler->visible() != on) ruler->setVisible(on);
  const ui::IRect r = rect();
  pass.place(*ruler, on ? ui::IRect{r.x, r.y, r.w, std::min(r.h, pass.px(arrangement_metrics::kRulerHeight))} : ui::IRect{});
}

}  // namespace pq::views::project_patch
