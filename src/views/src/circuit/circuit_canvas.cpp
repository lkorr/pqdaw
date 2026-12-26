// The circuit canvas (T4.2): view transform, level of detail, symbol tiles, wire drawing, culling, hit testing,
// selection and input. See pq/views/circuit/circuit_canvas.h.

#include "pq/views/circuit/circuit_canvas.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>
#include <span>
#include <unordered_map>

#include "../common/drag.h"
#include "../common/paint.h"
#include "pq/graph/atoms.h"
#include "pq/ui/face_painter.h"
#include "pq/ui/lines.h"
#include "pq/ui/raster.h"
#include "pq/ui/text.h"
#include "pq/ui/theme.h"
#include "pq/ui/tile_atlas.h"
#include "pq/views/circuit/cable_paint.h"
#include "pq/views/circuit/cables.h"

namespace pq::views::circuit {

using graph::Point2;
using ui::Rgba;
using ui::Vec2;

namespace {

constexpr uint32_t kTileBuildTexelsPerFrame = 1u << 20;

uint32_t wireEnd(const CircuitScene& sc, const SceneWire& sw, bool to) noexcept { return wireEndNode(sc, sw, to); }

constexpr float kInactiveAlpha = 0.3f;  // T4.15: inactive parts shown with Show Inactive
constexpr float kQuietGrey = 0.45f, kQuietWidth = 0.55f, kQuietAlpha = 0.45f;  // IS.5: SceneWire::quiet
// FD.2: a lane cable's tube against an ordinary cable's (WireStyle::lanes).
constexpr float kLaneCableWidth = 1.7f;
// SW.P6: a thin cable's halo (no flowing light) repaints when its glow moved this much (0.65 × 0.03 of its colour's
// alpha at the core: ~ 5 / 255); a glow damage run's padded box may cover this many times the band along its rope.
constexpr float kGlowStep = 0.03f;
constexpr float kGlowRunWaste = 1.6f;

// One body's two coverage tiles at one scale.
struct BodyTile {
  float scale = 0.0f;  // device px per world unit it was rasterised at
  float margin = 0.0f; // device px around the body box
  ui::TileAtlas::Tile fill, stroke;
  bool failed = false;
};

int32_t snapTop(float centre, float t) noexcept { return static_cast<int32_t>(std::floor(centre - t * 0.5f + 0.5f)); }
float snapCentre(float centre, float t) noexcept { return static_cast<float>(snapTop(centre, t)) + t * 0.5f; }
constexpr float kLeastName = 1.0f;  // IS.8b: logical px of a box's name: under that nothing of it is to be seen

}  // namespace

struct CircuitCanvas::Impl final : FaceHost {
  CircuitCanvas& self;
  std::shared_ptr<const CircuitScene> scene;
  View view;
  bool fitPending = false;
  bool fitReadable = false;  // M15: the pending / next fit is an open (readable), not F (the whole patch)
  bool stubsNearOnly = false;  // T5.x-circuit-chain
  double pillMinZoom = 0.0;    // T5.x-circuit-chain
  std::vector<uint32_t> boxNames;  // IS.8b: of `scene`'s labels, the names in plain boxes (drawn at every zoom)
  bool fitLeft = false;        // TMM.13-fix2: setFitAlignLeft
  double zoomMin = kMinZoom, zoomMax = kMaxZoom;  // MX.18: setZoomLimits
  bool farOff = false;                             // MX.18: setFarLevel(false)

  Stats stats;
  bool timed = false;

  Selection selection;
  std::vector<uint8_t> nodeSel, wireSel, wireLit;
  uint32_t markedWire = UINT32_MAX;  // CD.1: the cable a drop goes into: in the selection's colour, a wide halo
  CanvasHit hover;

  // input
  enum class DragMode : uint8_t { None, Pan, Band, Click };
  DragMode mode = DragMode::None;
  drag::Tracker tracker;
  Vec2 panLast{0, 0};
  Selection bandBase;  // the selection before a Shift band
  bool bandAdd = false;

  // zoom settle and tiles
  bool zooming = false;
  uint32_t settleTimer = 0;
  bool tilesWanted = false;
  std::unordered_map<uint64_t, BodyTile> tiles;  // by SymbolSpec::bodyKey
  ui::DrawList scratch, scratchOther;
  std::vector<uint8_t> raster;

  // Far level: world-anchored chunks (chunk (i, j) covers device-world px [i·C, (i+1)·C) × [j·C, (j+1)·C) at scale s).
  static constexpr float kChunk = 256.0f;
  static constexpr uint32_t kChunksPerFrame = 8;
  static constexpr int64_t kChunkBuildMicros = 300;  // build budget per frame (at least one chunk)
  struct ChunkKey {
    uint32_t scale;  // bits of the float scale
    int32_t i, j;
    bool operator==(const ChunkKey&) const = default;
  };
  struct ChunkHash {
    size_t operator()(const ChunkKey& k) const noexcept {
      return std::hash<uint64_t>()((static_cast<uint64_t>(k.scale) << 32) ^ (static_cast<uint64_t>(static_cast<uint32_t>(k.i)) << 16) ^
                                   static_cast<uint32_t>(k.j));
    }
  };
  struct FarChunk {
    ui::TileAtlas::Tile wires, nodes;
    bool hasWires = false, hasNodes = false, failed = false;
    bool visited = false;  // built (an empty chunk has no tiles)
  };
  std::unordered_map<ChunkKey, FarChunk, ChunkHash> chunks;
  float chunkScale = 0.0f;  // the scale whose chunks covered the whole view last (the stretch source)
  int32_t farI0 = 0, farI1 = -1, farJ0 = 0, farJ1 = -1;  // chunks the last Far paint showed
  float farScale = 0.0f;
  Rgba farWireCol = 0, farNodeCol = 0;
  float farThin = 1.0f;

  static uint32_t bitsOf(float f) noexcept {
    uint32_t u;
    std::memcpy(&u, &f, sizeof u);
    return u;
  }

  // Far-level geometry of the world rect into `dlW` (wires) and `dlN` (nodes), world → device = o + w·s.
  void drawFarRegion(ui::DrawList& dlW, ui::DrawList& dlN, double ox, double oy, float sc, float wx0, float wy0, float wx1,
                     float wy1, float thin, Rgba wireCol, Rgba nodeCol) {
    collectVisible(wx0, wy0, wx1, wy1);
    const CircuitScene& s = *scene;
    uint32_t lastCable = UINT32_MAX;
    for (const uint32_t sg : visSegs) {
      const SceneSegment& seg = s.segments[sg];
      if (!showWire(seg.wire)) continue;  // TX.block-drag: a lifted block's wires are drawn with it
      if (s.wires[seg.wire].cable) {  // TX.cables: its rest shape, thin and antialiased (once per cable)
        if (seg.wire != lastCable) farCable(dlW, seg.wire, ox, oy, sc, thin, wireCol);
        lastCable = seg.wire;
        continue;
      }
      const Point2 a = s.points[seg.point], b = s.points[seg.point + 1];
      // Sub-pixel jogs disappear under their neighbours' 1-px lines at this zoom: skip them.
      if (std::max(std::fabs(b.x - a.x), std::fabs(b.y - a.y)) * sc < 0.75f) continue;
      const float ax = static_cast<float>(ox + a.x * sc), ay = static_cast<float>(oy + a.y * sc);
      const float bx = static_cast<float>(ox + b.x * sc), by = static_cast<float>(oy + b.y * sc);
      if (a.y == b.y) dlW.addHLine(std::min(ax, bx) - thin * 0.5f, std::max(ax, bx) + thin * 0.5f, ay, wireCol, thin);
      else dlW.addVLine(ax, std::min(ay, by) - thin * 0.5f, std::max(ay, by) + thin * 0.5f, wireCol, thin);
      ++stats.segmentsPainted;
    }
    for (const uint32_t v : visNodes) {
      if (faced(v) || !showNode(v)) continue;  // TMM.4: faces are drawn over the chunks at every level
      const SceneNode& n = s.nodes[v];
      const ui::Rect rr{static_cast<float>(std::round(ox + n.x * sc)), static_cast<float>(std::round(oy + n.y * sc)),
                        static_cast<float>(std::round(ox + (n.x + n.w) * sc)), static_cast<float>(std::round(oy + (n.y + n.h) * sc))};
      if (rr.x1 <= rr.x0 || rr.y1 <= rr.y0) continue;
      dlN.addRectStroke(rr, nodeCol, 1.0f);
      ++stats.nodesPainted;
    }
  }

  // TX.cables: a cable's rest shape at the far level, world → device = o + w·s (a thin antialiased curve).
  void farCable(ui::DrawList& dl, uint32_t w, double ox, double oy, float sc, float thin, Rgba col) {
    const SceneWire& sw = scene->wires[w];
    farPts.clear();
    for (uint32_t i = 0; i < sw.pointCount; ++i) {
      const Point2 q = scene->points[sw.firstPoint + i];
      farPts.push_back({static_cast<float>(ox + q.x * sc), static_cast<float>(oy + q.y * sc)});
    }
    ui::smoothPolyline(dl, farPts, col, std::max(0.35f, thin - 0.6f));
    ++stats.segmentsPainted;
  }
  std::vector<Vec2> farPts;

  // A wire drawn over the Far picture (selection, hover).
  void farWire(ui::DrawList& dl, uint32_t w, double ox, double oy, float sc, float thin, Rgba col) {
    if (!scene || w >= scene->wires.size()) return;
    const SceneWire& sw = scene->wires[w];
    if (sw.cable) {
      farCable(dl, w, ox, oy, sc, thin + 0.5f, col);
      return;
    }
    for (uint32_t i = 0; i + 1 < sw.pointCount; ++i) {
      const Point2 a = scene->points[sw.firstPoint + i], b = scene->points[sw.firstPoint + i + 1];
      const float ax = static_cast<float>(ox + a.x * sc), ay = static_cast<float>(oy + a.y * sc);
      const float bx = static_cast<float>(ox + b.x * sc), by = static_cast<float>(oy + b.y * sc);
      if (a.y == b.y) dl.addHLine(std::min(ax, bx) - thin * 0.5f, std::max(ax, bx) + thin * 0.5f, ay, col, thin);
      else dl.addVLine(ax, std::min(ay, by) - thin * 0.5f, std::max(ay, by) + thin * 0.5f, col, thin);
    }
  }

  bool chunkReady(const ui::TileAtlas& atlas, const FarChunk& c) const noexcept {
    return c.visited && !c.failed && (!c.hasWires || atlas.valid(c.wires)) && (!c.hasNodes || atlas.valid(c.nodes));
  }

  void chunkQuads(ui::DrawList& dl, ui::TileAtlas& atlas, const FarChunk& c, float x, float y, float k) {
    const float inv = atlas.uvScale();
    auto quad = [&](const ui::TileAtlas::Tile& t, Rgba col) {
      atlas.touch(t.page);
      dl.addImage(ui::TileAtlas::texture(t.page), {x, y, x + static_cast<float>(t.w) * k, y + static_cast<float>(t.h) * k},
                  {static_cast<float>(t.x) * inv, static_cast<float>(t.y) * inv},
                  {static_cast<float>(t.x + t.w) * inv, static_cast<float>(t.y + t.h) * inv}, col);
    };
    if (c.hasWires) quad(c.wires, farWireCol);
    if (c.hasNodes) quad(c.nodes, farNodeCol);
  }

  // The Far level: chunks from tiles, stretched from the previous scale, or drawn directly. Returns whether a chunk of
  // this scale is missing (onFrame builds it).
  bool paintFar(ui::DrawList& dl, const ui::Theme& theme, const ui::IRect& clip, ui::TileAtlas* atlas, float thin) {
    const ui::IRect r = self.rect();
    const float sc = s();
    const double ox = std::round(r.x - view.x * sc), oy = std::round(r.y - view.y * sc);
    farWireCol = theme.circuit.wireParam;
    farNodeCol = theme.circuit.symbolStroke;
    farThin = thin;
    farScale = sc;
    const float C = kChunk;
    farI0 = static_cast<int32_t>(std::floor((clip.x - ox) / C));
    farI1 = static_cast<int32_t>(std::floor((clip.right() - 1 - ox) / C));
    farJ0 = static_cast<int32_t>(std::floor((clip.y - oy) / C));
    farJ1 = static_cast<int32_t>(std::floor((clip.bottom() - 1 - oy) / C));
    bool missing = false;
    const uint32_t key = bitsOf(sc);
    for (int32_t j = farJ0; j <= farJ1; ++j)
      for (int32_t i = farI0; i <= farI1; ++i) {
        const float x = static_cast<float>(ox + i * C), y = static_cast<float>(oy + j * C);
        // TX.block-drag: a chunk the lifted blocks or their wires were in is drawn directly without them while they are
        // lifted (its tile keeps them: it is right again once the drag ends without a new scene).
        const bool liftedHere = paintPass == 0 && liftTouches(static_cast<float>((x - ox) / sc), static_cast<float>((y - oy) / sc),
                                                         static_cast<float>((x + C - ox) / sc), static_cast<float>((y + C - oy) / sc));
        if (atlas && !liftedHere) {
          auto it = chunks.find({key, i, j});
          if (it != chunks.end() && chunkReady(*atlas, it->second)) {
            chunkQuads(dl, *atlas, it->second, x, y, 1.0f);
            ++stats.chunksFromTiles;
            continue;
          }
          const bool failed = it != chunks.end() && it->second.visited && it->second.failed;  // no room: drawn directly
          missing = missing || !failed;
          if (chunkScale > 0.0f && chunkScale != sc && stretched(dl, *atlas, ox, oy, sc, x, y)) {
            ++stats.chunksStretched;
            continue;
          }
        }
        // Directly, clipped to the chunk.
        dl.pushClip({x, y, x + C, y + C});
        drawFarRegion(dl, dl, ox, oy, sc, static_cast<float>((x - ox) / sc) - 1.0f, static_cast<float>((y - oy) / sc) - 1.0f,
                      static_cast<float>((x + C - ox) / sc) + 1.0f, static_cast<float>((y + C - oy) / sc) + 1.0f, thin, farWireCol,
                      farNodeCol);
        dl.popClip();
        ++stats.chunksDirect;
      }
    // Build ahead: the ring of chunks around the view, so a pan finds its next column ready.
    if (atlas && !missing)
      for (int32_t j = farJ0 - 1; j <= farJ1 + 1 && !missing; ++j)
        for (int32_t i = farI0 - 1; i <= farI1 + 1; ++i) {
          if (j >= farJ0 && j <= farJ1 && i >= farI0 && i <= farI1) continue;
          auto it = chunks.find({key, i, j});
          if (it == chunks.end() || !(chunkReady(*atlas, it->second) || (it->second.visited && it->second.failed))) {
            missing = true;
            break;
          }
        }
    return missing;
  }

  // Chunk (device rect at x, y) from the chunks of chunkScale, stretched; false when one of them is not ready.
  bool stretched(ui::DrawList& dl, ui::TileAtlas& atlas, double ox, double oy, float sc, float x, float y) {
    const float C = kChunk, k = sc / chunkScale, Ck = C * k;
    const int32_t p0 = static_cast<int32_t>(std::floor((x - ox) / Ck)), p1 = static_cast<int32_t>(std::floor((x + C - 1 - ox) / Ck));
    const int32_t q0 = static_cast<int32_t>(std::floor((y - oy) / Ck)), q1 = static_cast<int32_t>(std::floor((y + C - 1 - oy) / Ck));
    if ((p1 - p0 + 1) * (q1 - q0 + 1) > 64) return false;
    const uint32_t key = bitsOf(chunkScale);
    for (int32_t q = q0; q <= q1; ++q)
      for (int32_t p = p0; p <= p1; ++p) {
        auto it = chunks.find({key, p, q});
        if (it == chunks.end() || !chunkReady(atlas, it->second)) return false;
      }
    dl.pushClip({x, y, x + C, y + C});
    for (int32_t q = q0; q <= q1; ++q)
      for (int32_t p = p0; p <= p1; ++p)
        chunkQuads(dl, atlas, chunks.find({key, p, q})->second, static_cast<float>(ox + p * Ck), static_cast<float>(oy + q * Ck), k);
    dl.popClip();
    return true;
  }

  // Builds missing chunks of the last Far paint (≤ kChunksPerFrame). Returns true if it built any.
  bool buildFarChunks(ui::TileAtlas& atlas) {
    const float sc = farScale, C = kChunk;
    const uint32_t key = bitsOf(sc);
    uint32_t built = 0;
    bool more = false, visibleMissing = false;
    uint32_t builtVisible = 0;
    const auto t0 = std::chrono::steady_clock::now();
    // The visible chunks first, then the ring around them; within a time budget per frame (at least one chunk).
    for (int pass = 0; pass < 2 && !more; ++pass)
    for (int32_t j = farJ0 - pass; j <= farJ1 + pass && !more; ++j)
      for (int32_t i = farI0 - pass; i <= farI1 + pass; ++i) {
        if (pass == 1 && j >= farJ0 && j <= farJ1 && i >= farI0 && i <= farI1) continue;
        FarChunk& c = chunks[{key, i, j}];
        if (chunkReady(atlas, c) || (c.visited && c.failed)) continue;
        if (built > 0 && (built >= kChunksPerFrame ||
                          std::chrono::steady_clock::now() - t0 > std::chrono::microseconds(kChunkBuildMicros))) {
          more = true;
          visibleMissing = visibleMissing || pass == 0;
          break;
        }
        c = FarChunk{};
        const uint32_t tw = static_cast<uint32_t>(C), th = static_cast<uint32_t>(C);
        const double lox = -static_cast<double>(i) * C, loy = -static_cast<double>(j) * C;
        const float wx0 = static_cast<float>(i * C / sc) - 1.0f, wy0 = static_cast<float>(j * C / sc) - 1.0f;
        const float wx1 = static_cast<float>((i + 1) * C / sc) + 1.0f, wy1 = static_cast<float>((j + 1) * C / sc) + 1.0f;
        scratch.reset(tw, th);
        scratchOther.reset(tw, th);
        drawFarRegion(scratch, scratchOther, lox, loy, sc, wx0, wy0, wx1, wy1, farThin, ui::rgba(255, 255, 255), ui::rgba(255, 255, 255));
        for (int layer = 0; layer < 2; ++layer) {
          const ui::DrawList& src = layer == 0 ? scratch : scratchOther;
          if (src.empty()) continue;
          ui::TileAtlas::Tile& t = layer == 0 ? c.wires : c.nodes;
          if (!atlas.allocate(tw, th, t)) {
            c.failed = true;
            ++stats.tileFailures;
            break;
          }
          uint8_t* dst = atlas.write(t);
          const uint32_t pitch = ui::TileAtlas::rowPitch(t);
          ui::rasterizeCoverage(src, dst + pitch + 1, tw, th, pitch, {0.0f, 0.0f});
          (layer == 0 ? c.hasWires : c.hasNodes) = true;
        }
        c.visited = true;
        ++built;
        builtVisible += pass == 0 ? 1u : 0u;
        ++stats.tilesBuilt;
      }
    if (!visibleMissing) {  // the view is covered at this scale: it is the stretch source from now on, older scales go
      chunkScale = sc;
      for (auto it = chunks.begin(); it != chunks.end();)
        it = it->first.scale != key ? chunks.erase(it) : std::next(it);
    }
    tilesWanted = tilesWanted || more;
    return builtVisible > 0;  // the ring is not on screen: no repaint for it
  }

  // culling scratch
  std::vector<uint32_t> nodeStamp, segStamp;
  uint32_t stamp = 0;
  std::vector<uint32_t> visNodes, visSegs;
  std::vector<uint32_t> boxNodes;  // MX.11: visible nodes under their boxZoom (drawn as their box outlines)
  std::vector<Vec2> pts, offA, offB;

  // info text
  mutable std::string infoTitle, infoBody;

  // ---- TMM.4: meta-module faces ----
  struct Hosted {
    uint32_t node = 0;   // scene node
    uint32_t entry = 0;  // index into scene->faces
    std::unique_ptr<Face> face;
    std::vector<FaceJack> jacks;
    uint32_t owner = 0;  // TMM.7: the instance (SceneFace owner, path): a new scene keeps its face
    std::string path;
    bool bound = false;
    bool panel = false;  // TX.panel-faces: a device's panel (panelMaker), else a meta face
    float scale = 1.0f;  // TX.resize: its node's SceneNode::scale (face-local units = world units / scale)
    uint64_t tileSalt = 0;  // TX.resize: a scaled face's tiles are its own (0: shared by its type at scale 1)
    int8_t shown = -1;      // SM.10: what Face::setShown last said (−1: nothing yet)
    uint64_t lookedAt = 0;  // the frame (ui::PaintContext::frame) whose paint asked whether it is in view
    bool redraw = false;    // AQ.6: a layer of it was drawn without a tile of its scale (redrawFaces)
    bool waits = false;     // its face is not made (sparse: ensureFace makes it)
    double seenAt = 0.0;    // sparse: when it was last on screen, as sweepFaces and showFace saw it (or made)
    std::vector<std::pair<uint32_t, double>> local;  // … and what the face dropped kept (Face::saveLocal)
    const meta::Type* type = nullptr;                // SceneFace::type
    MetaFace* meta() const noexcept { return panel ? nullptr : static_cast<MetaFace*>(face.get()); }
  };
  mutable std::vector<Hosted> faces;  // (mutable: a const question about one block makes its face, ensureFace)
  size_t eagerFaces = kEagerFaces;
  bool sparse = false;         // this scene's faces are made when seen (buildFaces decides)
  bool facesWait = false;      // the last paint left blocks on screen without their faces: the next goes on
  bool facesNew = false;       // faces were made since onFacesMade
  bool plainNode = false;      // a maker had no face for its block after all: the chunks draw that block now
  size_t facesKept = kFacesKept;
  uint32_t facesInFrame = 0;   // made in the frame `facesFrame` (ui::PaintContext::frame)
  uint64_t facesFrame = 0;
  uint32_t sweepTimer = 0;
  std::vector<int32_t> faceOf;  // per scene node: index into faces, or -1
  std::vector<uint32_t> controlWires;  // TX.mod-all: the scene wires that end on a face's control (SceneWire::control)
  std::vector<uint32_t> metaIdx, panelIdx;  // TX.panel-faces: faces' indices by kind (faceAt / panelAt)
  uint32_t pumpTimer = 0;     // TX.panel-faces: the faces' own clock (Face::nextWake)
  double pumpDue = std::numeric_limits<double>::infinity();
  bool pumpWanted = false;    // a face asked for an update (faceNeedsUpdate): the next frame runs it
  std::unordered_map<uint64_t, ui::LayerTile> faceTiles;  // static layers by (type, layer), at one scale each
  bool facesShown = true;
  int32_t faceCapture = -1;  // the face a press went to (its drag runs until Up)
  int32_t faceWheel = -1;    // VZ.9: the face a wheel run went to (any other pointer event ends it: one undo step)
  int32_t faceHover = -1;
  const ui::PointerEvent* facesDoneFor = nullptr;  // BR.U: the event a subclass already handed to the faces (FacesDone)
  uint32_t faceTimer = 0;
  std::vector<ui::Rect> faceRects;
  mutable std::string faceTitle, faceBody;

  int32_t faceFocus = -1;    // TMM.7: the face the last press went to (it gets keys first: a keyframe's Delete)

  // IS.8b: a box (gain, tanh, frac …) has nothing but its name to say what it is: it is part of the block, as a panel's text is of
  // the panel, and drawn as that is, by a FacePainter: as large as the block is, a thin bar where it is too small to read.
  bool boxName(const SceneLabel& lb) const noexcept {
    if (lb.role != SceneLabel::Role::Title || lb.node >= scene->nodes.size()) return false;
    const Symbol sym = scene->specs[scene->nodes[lb.node].spec].symbol;
    return sym == Symbol::Box || sym == Symbol::Unknown;
  }
  void findBoxNames() {
    boxNames.clear();
    if (scene)
      for (uint32_t i = 0; i < scene->labels.size(); ++i)
        if (boxName(scene->labels[i])) boxNames.push_back(i);
  }
  bool faced(uint32_t v) const noexcept { return facesShown && v < faceOf.size() && faceOf[v] >= 0; }
  // A static layer's tile key: the type and layer, and the face's per-instance key (TMM.7: 0 = shared by the type).
  // TX.resize: a scaled face's tiles are rasterised at its own px per unit, so they are its own (Hosted::tileSalt: by
  // instance, not by scale — while its scale changes, the tile it had is stretched, as for a zoom, until it settles).
  // TMM.13-fix1 L15: the fields mixed, not packed (the type's pointer << 3 ^ layer collided for layer >= 8).
  static uint64_t faceKey(const Face& f, uint32_t layer, uint64_t salt) {
    const uint64_t base = (static_cast<uint64_t>(reinterpret_cast<uintptr_t>(f.metaType())) * 0xD6E8FEB86659FD93ull) ^
                          ((static_cast<uint64_t>(layer) + 1) * 0xC2B2AE3D27D4EB4Full) ^ (salt * 0x165667B19E3779F9ull);
    const uint64_t inst = f.staticKey(layer);
    return inst == 0 ? base & ~(1ull << 63) : (base ^ (inst * 0x9E3779B97F4A7C15ull)) | 1ull << 63;
  }
  // Drops tiles no hosted face uses any more (instance keys change with their data) once the map has grown.
  void pruneFaceTiles() {
    if (faceTiles.size() <= 32 + 4 * faces.size()) return;
    std::unordered_map<uint64_t, ui::LayerTile> keep;
    for (const Hosted& h : faces)
      for (uint32_t layer = 0; h.face && layer < h.face->staticLayerCount(); ++layer) {
        const uint64_t k = faceKey(*h.face, layer, h.tileSalt);
        auto it = faceTiles.find(k);
        if (it != faceTiles.end()) keep.emplace(k, it->second);
      }
    faceTiles.swap(keep);
  }

  // TMM.7: a new scene keeps the faces of the instances it still shows (same type, owner and path): their bindings,
  // their own state (a selected keyframe, voice fades) and any drag in progress survive a rebuild — which a face's own
  // edit can cause while its handler runs (a setting is structural: the host rebuilds synchronously). Faces that go
  // are retired, not destroyed, until the next paint, so a handler that caused the rebuild returns into a live object.
  std::vector<std::unique_ptr<Face>> retired;
  int32_t indexOf(const Face* f) const noexcept {
    if (f == nullptr) return -1;  // (a face not made)
    for (size_t i = 0; i < faces.size(); ++i)
      if (faces[i].face.get() == f) return static_cast<int32_t>(i);
    return -1;
  }

  bool rescaled = false;  // TX.resize: the last buildFaces kept a face whose node's scale changed
  // BR.B: buildFaces' count, and whether the canvas is painting. A face's own call (a panel's paint that rebuilds its
  // elements under an open drag and so cancels the drag's gesture) can reach the host's document handler, whose rebuild
  // would rebuild `faces` under a loop over them (the 2026-11-19 crash: paintFaces read a face moved out of the old
  // vector). Every loop that calls into faces checks the count after each face and stops when it moved; the paint then
  // stops and paints again the next frame. The project patch view defers its rebuild while painting() instead.
  uint64_t facesBuilt = 0;
  uint32_t painting = 0;
  bool facesRebuiltInPaint = false;
  bool repaintNext = false;  // (a damage added during a paint is cleared with the paint's: onFrame adds it)

  void buildFaces() {
    ++facesBuilt;
    rescaled = false;
    std::vector<Hosted> old;
    old.swap(faces);
    sparse = scene != nullptr && scene->faces.size() > eagerFaces;
    auto ptrAt = [&](int32_t i) -> const Face* {
      return i >= 0 && static_cast<size_t>(i) < old.size() ? old[static_cast<size_t>(i)].face.get() : nullptr;
    };
    const Face *capture = ptrAt(faceCapture), *hoverFace = ptrAt(faceHover), *focus = ptrAt(faceFocus);
    Face* wheelFace = faceWheel >= 0 && static_cast<size_t>(faceWheel) < old.size() ? old[static_cast<size_t>(faceWheel)].face.get() : nullptr;
    faceCapture = faceHover = faceFocus = faceWheel = -1;
    faceOf.assign(scene ? scene->nodes.size() : 0, -1);
    controlWires.clear();
    for (uint32_t w = 0; scene && w < scene->wires.size(); ++w)
      if (scene->wires[w].control != UINT32_MAX) controlWires.push_back(w);
    metaIdx.clear();
    panelIdx.clear();
    size_t next = 0;  // the old face after the last one found
    for (uint32_t e = 0; scene && e < scene->faces.size(); ++e) {
      const SceneFace& f = scene->faces[e];
      if (f.node >= scene->nodes.size() || (f.type == nullptr && !f.panel)) continue;
      std::unique_ptr<Face> face;
      bool reused = false;
      float prevScale = 1.0f;
      std::vector<FaceJack> jacks;
      std::string path;
      auto same = [&](const Hosted& o) {
        ++stats.faceSteps;
        return (o.face || o.waits) && o.panel == f.panel && (f.panel || o.type == f.type) && o.owner == f.owner && o.path == f.path;
      };
      double seenAt = 0.0;
      std::vector<std::pair<uint32_t, double>> local;
      auto take = [&](Hosted& o) {
        face = std::move(o.face);
        o.waits = false;
        seenAt = o.seenAt;
        local = std::move(o.local);
        reused = true;
        prevScale = o.scale;
        jacks = std::move(o.jacks);  // SW.P3: its buffers (refilled below)
        path = std::move(o.path);
      };
      // SW.P3: a re-layout keeps the faces in their order: the one after the last found first, or the next (one went), then
      // any (the scan is faces × old faces, string compares, every S-drag step). A new face leaves `next` where it is, so those behind it
      // are found at once too.
      size_t at = next;
      while (at < old.size() && at < next + 2 && !same(old[at])) ++at;
      if (at >= old.size() || at == next + 2)
        for (at = 0; at < old.size() && !same(old[at]);) ++at;
      if (at < old.size()) {
        take(old[at]);
        next = at + 1;
      }
      const bool wasThere = face != nullptr;
      if (!face && !sparse) {
        face = makeFaceOf(f);
        if (face && !local.empty()) face->restoreLocal(local);  // (a scene that has become small again)
        if (!face) continue;
      }
      if (face) face->attach(this);
      Hosted h;
      h.waits = !face;
      h.type = f.type;
      h.seenAt = seenAt;
      if (!face) h.local = std::move(local);
      h.node = f.node;
      h.entry = e;
      h.owner = f.owner;
      h.path = reused ? std::move(path) : f.path;  // (reused: the same text)
      h.jacks = std::move(jacks);
      h.jacks.clear();
      h.jacks.reserve(scene->nodes[f.node].pinCount);
      h.bound = wasThere;
      h.panel = f.panel;
      h.face = std::move(face);
      const SceneNode& n = scene->nodes[f.node];
      h.scale = n.scale > 0.0f ? n.scale : 1.0f;
      if (h.scale != 1.0f)
        h.tileSalt = (static_cast<uint64_t>(h.owner) * 0x9E3779B97F4A7C15ull ^ std::hash<std::string>()(h.path) * 0xC2B2AE3D27D4EB4Full) | 8ull;
      // A kept face whose block was rescaled (an S-drag step): its tiles and a panel's layout wait until the scale
      // settles, as for a zoom (stretched meanwhile).
      if (wasThere && h.scale != prevScale) rescaled = true;
      for (uint32_t k = 0; k < n.pinCount; ++k) {
        const ScenePin& pin = scene->pins[n.firstPin + k];
        FaceJack j;
        j.at = {(pin.x - n.x) / h.scale, (pin.y - n.y) / h.scale};
        j.input = pin.input;
        j.connected = pin.connected;
        j.visible = pin.visible && !pin.orbit && pin.socket == 0;  // TX.orbit-ports: the canvas draws an orbiting port (off
                                                                    // the face); MX.4: and a socket (a panel's jack)

        if (pin.label != UINT32_MAX) j.name = scene->strings[pin.label];
        h.jacks.push_back(j);
      }
      faceOf[f.node] = static_cast<int32_t>(faces.size());
      (h.panel ? panelIdx : metaIdx).push_back(static_cast<uint32_t>(faces.size()));
      faces.push_back(std::move(h));
    }
    for (Hosted& o : old)
      if (o.face) retired.push_back(std::move(o.face));
    // TX.panel-faces: a retired face is kept alive (a handler of its may be running) but leaves the host.
    for (const std::unique_ptr<Face>& f : retired) {
      f->setShown(false);  // SM.10: off the screen (its reader may stop)
      f->attach(nullptr);
    }
    faceCapture = indexOf(capture);
    faceWheel = indexOf(wheelFace);
    if (wheelFace != nullptr && faceWheel < 0) wheelFace->endWheel();  // (retired: its run ends now)
    faceHover = indexOf(hoverFace);
    faceFocus = indexOf(focus);
    bindFaces(false);
    syncTextInput();
  }

  // Binds the faces through the host's binder (all: the host's state moved; else only the faces new to this scene).
  void bindFaces(bool all) {
    for (Hosted& h : faces)
      if (h.face && (all || !h.bound) && !h.panel) bindFace(h);  // TX.panel-faces: a panel is bound by its maker
  }
  void bindFace(Hosted& h) {
    CircuitCanvas::FaceBinding b;
    if (self.faceBinder) b = self.faceBinder(scene->faces[h.entry]);
    h.meta()->bind(std::move(b.target), b.voices);
    if (h.meta()->wantsAnalysis()) h.meta()->setAnalysis(std::move(b.analysis), [this] { self.wakeFaces(); });  // TX.spectrum
    h.bound = true;
  }

  // ---- sparse faces (circuit_canvas.h) ----
  std::unique_ptr<Face> makeFaceOf(const SceneFace& f) const {
    if (f.panel) return self.panelMaker ? self.panelMaker(f) : nullptr;  // TX.panel-faces
    return makeFace(*f.type);
  }
  double clock() const noexcept { return self.tree() != nullptr ? self.tree()->now() : 0.0; }
  // Face `i`, made now if it was not (null: its maker has none — the node is a plain block from here on).
  Face* ensureFace(size_t i) const {
    if (i >= faces.size()) return nullptr;
    if (faces[i].face || !faces[i].waits || !scene) return faces[i].face.get();
    Impl& me = const_cast<Impl&>(*this);
    const uint64_t built = facesBuilt;
    std::unique_ptr<Face> made = makeFaceOf(scene->faces[faces[i].entry]);
    if (built != facesBuilt) return nullptr;  // (its making rebuilt the faces)
    Hosted& h = faces[i];
    h.waits = false;
    if (!made) {
      me.faceOf[h.node] = -1;
      me.plainNode = me.facesWait = true;  // (onFrame: this may be a paint)
      self.requestFrame();
      return nullptr;
    }
    made->attach(&me);
    if (!h.local.empty()) made->restoreLocal(h.local);
    h.local.clear();
    h.face = std::move(made);
    h.seenAt = clock();
    if (!h.panel) me.bindFace(h);
    me.facesNew = true;
    me.armSweep();
    self.requestFrame();  // (onFacesMade)
    return h.face.get();
  }
  bool tooSmall(const Hosted& h) const noexcept {
    const SceneNode& n = scene->nodes[h.node];
    return std::max(n.w, n.h) * s() < kLeastFacePx * uiScale();
  }
  // paintFaces at a block without its face: true: it has it now. Else the block is drawn plain here, if it is in `clip`.
  bool faceForPaint(size_t i, ui::PaintContext& ctx, const ui::IRect& clip) {
    const Hosted& h = faces[i];
    const SceneNode& n = scene->nodes[h.node];
    if (!h.waits || n.hidden || !showNode(h.node)) return false;
    const float x0 = devX(n.x), y0 = devY(n.y), x1 = devX(n.x + n.w), y1 = devY(n.y + n.h);
    if (x1 < static_cast<float>(clip.x) - 2.0f || x0 > static_cast<float>(clip.right()) + 2.0f ||
        y1 < static_cast<float>(clip.y) - 2.0f || y0 > static_cast<float>(clip.bottom()) + 2.0f)
      return false;
    const ui::Theme& th = *ctx.res.theme;
    if (boxed(h.node)) {
      boxOutline(ctx.dl, h.node, ui::mulAlpha(th.circuit.symbolStroke, 0.8f), th, ctx.res.text);
      return false;
    }
    if (ctx.frame == 0 || ctx.frame != facesFrame) {
      facesFrame = ctx.frame;
      facesInFrame = 0;
    }
    if (!tooSmall(h) && !zooming && facesInFrame < kFacesPerFrame) {
      ++facesInFrame;
      return ensureFace(i) != nullptr;
    }
    if (!tooSmall(h) && !zooming) facesWait = true;  // (zooming: the settled frame paints again)
    const bool sel = h.node < nodeSel.size() && nodeSel[h.node] != 0;
    const ui::Rect r{std::round(x0), std::round(y0), std::max(std::round(x0) + 1.0f, std::round(x1)), std::max(std::round(y0) + 1.0f, std::round(y1))};
    ctx.dl.addRectFilled(r, sel ? th.circuit.selected : th.face.frame);
    if (r.x1 - r.x0 > 2.0f && r.y1 - r.y0 > 2.0f) ctx.dl.addRectFilled({r.x0 + 1.0f, r.y0 + 1.0f, r.x1 - 1.0f, r.y1 - 1.0f}, th.face.body);
    return false;
  }
  void armSweep() {
    if (sparse && sweepTimer == 0 && self.tree() != nullptr) sweepTimer = self.requestTimer(kFaceKeepSeconds);
  }
  // On the sweep's timer: drops the faces long out of sight (circuit_canvas.h), oldest first; armed again while any is.
  void sweepFaces() {
    if (!sparse || !scene) return;
    const double now = clock();
    const bool away = !facesShown || shownRect().empty();
    std::vector<std::pair<double, size_t>> out;  // since when, which
    for (size_t i = 0; i < faces.size(); ++i) {
      Hosted& h = faces[i];
      if (!h.face) continue;
      const auto at = static_cast<int32_t>(i);
      const bool busy = at == faceCapture || at == faceFocus || at == faceHover || at == faceWheel || h.face->dragging() || h.face->popupRect();
      if (busy || (!away && faceVisible(h) && !tooSmall(h))) h.seenAt = now;
      else out.emplace_back(h.seenAt, i);
    }
    if (out.size() > facesKept && painting == 0) {
      std::sort(out.begin(), out.end());
      size_t left = out.size();
      for (const auto& [since, i] : out) {
        if (left <= facesKept || now - since < kFaceKeepSeconds) break;
        --left;
        Hosted& h = faces[i];
        h.local.clear();
        h.face->saveLocal(h.local);
        h.face->setShown(false);
        h.face->attach(nullptr);
        h.face.reset();
        h.waits = true;
        h.bound = h.redraw = false;
        h.shown = -1;
      }
    }
    // (Again while one is not yet out of sight for long: its face may go then, and its feed's history.)
    if (painting != 0 || std::any_of(out.begin(), out.end(), [&](const auto& o) { return now - o.first < kFaceKeepSeconds; })) armSweep();
    if (self.onFacesDropped) self.onFacesDropped();
  }

  // The face whose block is under a device point (-1: none). TX.orbit-ports: a face's floating panel first (over all).
  int32_t faceUnder(Vec2 d) const noexcept {
    if (!facesShown || !scene || !self.rect().contains(d)) return -1;
    if (const int32_t p = popupUnder(d); p >= 0) return p;
    const Point2 w = self.toWorld(d);
    // TX.block-drag: a lifted face is where it is drawn (over the others: first).
    // TX.drag-grow: then the shifted ones (drawn over the scene, under the lifted), then the rest.
    for (const int lift : {1, 2, 0}) {
      if (lift > 0 && !anyLift()) continue;
      for (size_t i = faces.size(); i-- > 0;) {
        const uint8_t k = layerOf(faces[i].node);
        if ((lift == 1 ? k != 1 : lift == 2 ? k < kShiftLayer0 : k != 0)) continue;
        const SceneNode& n = scene->nodes[faces[i].node];
        // TX.block-drag: a miniature has no controls (it is the block); MX.11: a face in a circuit area has them from
        // its zoom on (below it the press is the area's face's). BR20.D: a block scaled down is a miniature only while
        // it is also drawn that small (a block placed at a deep zoom is scaled down to look its usual size there).
        if (n.minZoom > 0.0f ? view.zoom < n.minZoom : miniatureFace(faces[i].scale, view.zoom)) continue;
        const Point2 o = shiftOf(faces[i].node);
        const float x = w.x - o.x, y = w.y - o.y;
        if (!n.hidden && x >= n.x && x <= n.x + n.w && y >= n.y && y <= n.y + n.h && ensureFace(i) != nullptr) return static_cast<int32_t>(i);
      }
    }
    return -1;
  }

  FacePointer pointerOf(int32_t i, const ui::PointerEvent& e, FacePointer::Kind kind) const {
    const Hosted& h = faces[static_cast<size_t>(i)];
    const Point2 w = self.toWorld(e.pos);
    FacePointer fp;
    fp.kind = kind;
    fp.local = localOf(h, w);
    fp.device = e.pos;
    fp.pxPerUnit = s() * h.scale;
    fp.uiScale = uiScale();
    fp.mods = e.mods;
    fp.clicks = e.clickCount;
    fp.wheel = e.wheel;
    fp.room = self.rect().toRect();  // BR.ui: a floating panel opens where the canvas shows it
    if (e.button != ui::PointerButton::None) fp.button = e.button;
    return fp;
  }

  // TX.resize: a world point in face `h`'s own units (its node may be scaled).
  ui::Vec2 localOf(const Hosted& h, Point2 w) const noexcept {
    const SceneNode& n = scene->nodes[h.node];
    const Point2 o = shiftOf(h.node);  // TX.block-drag
    return {(w.x - o.x - n.x) / h.scale, (w.y - o.y - n.y) / h.scale};
  }

  bool faceVisible(const Hosted& h) const noexcept {
    if (boxed(h.node)) return false;  // MX.11: drawn as its box (not laid out, no tiles, no polls)
    const SceneNode& n = scene->nodes[h.node];
    const Point2 o = shiftOf(h.node);  // TX.block-drag
    const float x = n.x + o.x, y = n.y + o.y;
    const ui::IRect r = self.rect();
    return !n.hidden && devX(x + n.w) >= static_cast<float>(r.x) && devX(x) <= static_cast<float>(r.right()) &&
           devY(y + n.h) >= static_cast<float>(r.y) && devY(y) <= static_cast<float>(r.bottom());
  }

  // SM.10: tells a face whether it is on screen when that changes (Face::setShown) — on it at a size worth it
  // (Face::leastShownPx).
  void showFace(Hosted& h, bool on) {
    if (!h.face) return;
    if (const float least = on ? h.face->leastShownPx() : 0.0f; least > 0.0f) {
      const ui::Vec2 ws = h.face->worldSize();
      on = std::min(ws.x, ws.y) * s() * h.scale >= least * uiScale();
    }
    const int8_t v = on ? 1 : 0;
    if (h.shown == v) return;
    if (!on && sparse) {
      h.seenAt = clock();
      armSweep();
    }
    h.shown = v;
    h.face->setShown(on);
  }
  void hideFaces() {
    for (Hosted& h : faces) showFace(h, false);
  }
  // AQ.9: the canvas as it is on screen (empty: its view is hidden): what its faces and cables damage, and whether anybody
  // sees what a poll would find.
  ui::IRect shownRect() const noexcept {
    const ui::UiTree* tr = self.tree();
    return tr != nullptr ? tr->shownPart(self, self.rect()) : ui::IRect{};
  }

  // On the readout grid (OP.2) while a visible face's reader is live: new voice records damage that face's live rects only.
  void pollFaces() {
    if (!facesShown || !scene) return;
    bool live = false;
    ui::UiTree* tr = self.tree();
    const ui::IRect on = shownRect();
    if (tr != nullptr && on.empty()) {  // AQ.9: (the next paint polls them again)
      hideFaces();
      return;
    }
    const uint64_t built = facesBuilt;
    for (size_t i = 0; i < faces.size() && built == facesBuilt; ++i) {
      Hosted& h = faces[i];
      if (!h.face) continue;
      VoiceTapReader* rd = h.face->voices();
      const bool vis = faceVisible(h);
      showFace(h, vis);  // SM.10
      if (!vis) continue;
      const bool frame = h.face->frameTick();  // DT.1: a compare per element
      const bool ghosts = h.face->pollGhosts();  // bug-mod-ghost
      const bool ticked = frame | ghosts;
      if (built != facesBuilt) break;  // BR.B: rebuilt by a face's call
      h.face->tellShown(facePart(h, on));  // CP.13a
      live = live || h.face->ticking() || h.face->ghostsLive();
      if (rd == nullptr && !ticked) continue;
      if (rd != nullptr) h.face->setShownPart(facePart(h, on));  // AQ.9
      const bool polled = rd != nullptr && h.face->pollVoices();
      if (built != facesBuilt) break;  // BR.B
      if ((ticked | polled) && tr != nullptr) {
        faceRects.clear();
        // PX.4: a group panel's elements that moved (not the whole panel; a face that cannot tell, its live rects).
        // SW.P2: a moved ghost repaints only the controls whose ghost moved.
        if ((frame || polled) && !h.face->movedRects(faceRects)) h.face->liveRects(faceRects);
        if (ghosts && !h.face->ghostRects(faceRects)) h.face->liveRects(faceRects);
        damageFaceRects(h, faceRects);
      }
      live = live || (rd != nullptr && (rd->live() || h.face->animating()));
    }
    if (live && faceTimer == 0 && tr != nullptr) faceTimer = self.requestReadoutTimer();
  }

  // Device rect `r` in face h's own units.
  ui::Rect facePart(const Hosted& h, const ui::IRect& r) const noexcept {
    SceneNode n = scene->nodes[h.node];
    n.x += shiftOf(h.node).x, n.y += shiftOf(h.node).y;  // TX.block-drag
    const float x = devX(n.x), y = devY(n.y), k = std::max(1e-6f, s() * h.scale);
    return {(static_cast<float>(r.x) - x) / k, (static_cast<float>(r.y) - y) / k, (static_cast<float>(r.right()) - x) / k,
            (static_cast<float>(r.bottom()) - y) / k};
  }

  // Face-local rects of face h, damaged in device px (grown by 2 for anti-aliasing, clipped to the canvas).
  void damageFaceRects(const Hosted& h, const std::vector<ui::Rect>& rects) {
    ui::UiTree* tr = self.tree();
    if (tr == nullptr || !scene) return;
    SceneNode n = scene->nodes[h.node];
    n.x += shiftOf(h.node).x, n.y += shiftOf(h.node).y;  // TX.block-drag
    const ui::IRect cr = shownRect();
    const float k = h.scale;
    for (const ui::Rect& lr : rects) {
      const ui::Rect d{devX(n.x + lr.x0 * k) - 2.0f, devY(n.y + lr.y0 * k) - 2.0f, devX(n.x + lr.x1 * k) + 2.0f,
                       devY(n.y + lr.y1 * k) + 2.0f};
      const ui::Rect c{std::max(d.x0, static_cast<float>(cr.x)), std::max(d.y0, static_cast<float>(cr.y)),
                       std::min(d.x1, static_cast<float>(cr.right())), std::min(d.y1, static_cast<float>(cr.bottom()))};
      if (c.x1 > c.x0 && c.y1 > c.y0) tr->damage().add(c);
    }
  }

  // Draws every visible face: static layers from tiles (or directly), then jacks and the live layer.
  // CB.2: `level` ≥ 0: only the faces of the nodes at that SceneNode::level (the canvas paints a level's signal cables
  // before its faces); −1: all.
  void paintFaces(ui::PaintContext& ctx, const ui::IRect& clip, ui::TileAtlas* atlas, bool& missing, int level = -1) {
    if (!facesShown || faces.empty()) return;
    const Stage clocked(self, &Stats::facesMs);
    const ui::Theme& th = *ctx.res.theme;
    bool wantTimer = false;
    const uint64_t built = facesBuilt;
    for (size_t i = 0; i < faces.size(); ++i) {
      Hosted& h = faces[i];
      const SceneNode& n = scene->nodes[h.node];
      if (level >= 0 && n.level != level) continue;
      if (!h.face && !faceForPaint(i, ctx, clip)) {
        if (built != facesBuilt) {  // BR.B (see below)
          facesRebuiltInPaint = true;
          return;
        }
        continue;
      }
      if (ctx.frame == 0 || h.lookedAt != ctx.frame) {  // (every pass of a frame: the same answer)
        h.lookedAt = ctx.frame;
        ++stats.faceLooks;
        const bool on = faceVisible(h), came = on && h.shown != 1;
        showFace(h, on);                      // SM.10
        if (came) (void)h.face->frameTick();  // CP.13a: (as PanelHost::paint)
        if (built != facesBuilt) {            // BR.B (see below)
          facesRebuiltInPaint = true;
          return;
        }
      }
      if (n.hidden || !showNode(h.node)) continue;  // TX.block-drag: a lifted face in the lifted pass
      const float sc = s() * h.scale;  // TX.resize: a scaled node's face at its own px per unit
      const float x0 = devX(n.x), y0 = devY(n.y), x1 = devX(n.x + n.w), y1 = devY(n.y + n.h);
      if (x1 < static_cast<float>(clip.x) - 2.0f || x0 > static_cast<float>(clip.right()) + 2.0f ||
          y1 < static_cast<float>(clip.y) - 2.0f || y0 > static_cast<float>(clip.bottom()) + 2.0f)
        continue;
      if (boxed(h.node)) {  // MX.11: too small for its face: its box (BR.Y: a sketch — its equation or name in it)
        boxOutline(ctx.dl, h.node, ui::mulAlpha(th.circuit.symbolStroke, 0.8f), th, ctx.res.text);
        continue;
      }
      Face& f = *h.face;
      const Vec2 o{std::round(x0), std::round(y0)};
      // SW.U3 (TH.3 leftover, Theme::Style::device Chip): an engine face (Wavetable, Envelope …; a group panel paints
      // its own chip plate) is a chip too — a row of pins down each side just outside its plate (one every 9 units, off
      // the corners) and the chip's frame over its edge (after its live layer, below). ≈ height / 9 quads a side.
      const bool chip = !h.panel && th.style.device == ui::Theme::DeviceStyle::Chip && sc * 3.0f >= 1.5f;
      if (chip) {
        const Rgba pin = ui::lerp(th.face.frame, th.face.handle, 0.5f);
        const float pw = std::round(3.0f * sc), ph = std::max(1.0f, std::round(3.0f * sc)), pitch = 9.0f * sc;
        for (float y = y0 + 7.0f * sc; y + ph <= y1 - 7.0f * sc; y += pitch) {
          const float py = std::round(y);
          ctx.dl.addRectFilled({o.x - pw, py, o.x, py + ph}, pin);
          ctx.dl.addRectFilled({std::round(x1), py, std::round(x1) + pw, py + ph}, pin);
        }
      }
      if (f.needsPrepare(sc)) missing = true;  // TX.panel-faces: a panel's layout at this scale (built in onFrame)
      const uint32_t layers = f.staticAt(sc) ? f.staticLayerCount() : 0;  // TX.panel-faces: a panel's only far out
      for (uint32_t layer = 0; layer < layers; ++layer) {
        const Rgba col = f.staticLayerColour(th, layer);
        bool drawn = false;
        // TMM.7: a per-instance layer of a face being dragged changes with every step (a knob re-bakes it): drawn
        // directly until the drag ends, no tile built per step.
        const bool volatileLayer = f.dragging() && f.staticKey(layer) != 0;
        if (atlas && !volatileLayer) {
          auto it = faceTiles.find(faceKey(f, layer, h.tileSalt));
          if (it != faceTiles.end() && ui::layerReady(*atlas, it->second)) {
            ui::drawLayer(ctx.dl, *atlas, it->second, o, sc, col);
            drawn = true;
            if (it->second.scale == sc) {
              ++stats.faceLayersFromTiles;
            } else {
              ++stats.faceLayersStretched;
              missing = h.redraw = true;
            }
          } else if (!(it != faceTiles.end() && it->second.failed && it->second.scale == sc)) {
            missing = h.redraw = true;
          }
        }
        if (!drawn) {
          ui::FacePainter p(ctx.dl, {o, sc});
          p.setTint(col);
          f.paintStatic(p, layer);
          ++stats.faceLayersDirect;
        }
      }
      if (built != facesBuilt) {  // BR.B (see below)
        facesRebuiltInPaint = true;
        return;
      }
      FaceEnv env;
      env.theme = &th;
      env.uiScale = ctx.scale.factor;
      env.selected = h.node < nodeSel.size() && nodeSel[h.node] != 0;
      env.hovered = hover.kind == CanvasHit::Kind::Node && hover.index == h.node;
      env.jacks = h.jacks;
      env.frame = ctx.frame;
      env.sparse = sparse;
      ui::FacePainter p(ctx.dl, {o, sc});
      p.setText(ctx.res.text);
      p.setImages(ctx.res.images);  // TX.spectrogram: a face with its own texture
      f.paintJacks(p, env);
      f.paintGhosts(p, env);  // bug-mod-ghost: under the live layer (a group panel's are in its paintLive)
      f.paintLive(p, env);
      if (built != facesBuilt) {  // BR.B: the face's paint rebuilt the faces (h is gone with them): this paint stops
        facesRebuiltInPaint = true;
        return;
      }
      if (chip) {  // SW.U3: the chip's frame (with a pin-1 dot at its top-left)
        const float fw = std::max(1.0f, std::round(1.2f * sc));
        ctx.dl.addRectStroke({o.x, o.y, std::round(x1), std::round(y1)}, th.face.frame, fw);
        ctx.dl.addCircleFilled({o.x + 4.0f * sc, o.y + 4.0f * sc}, std::max(1.0f, 1.4f * sc), th.face.frame);
      }
      if (h.panel) {
        ++stats.panelsPainted;  // TX.panel-faces
      } else {
        stats.facePrimitives += p.primitives();
        ++stats.facesPainted;
      }
      wantTimer = wantTimer || f.ticking() || f.ghostsLive() || (f.voices() != nullptr && (f.voices()->live() || f.animating()));
    }
    if (wantTimer && faceTimer == 0) faceTimer = self.requestReadoutTimer();
  }

  // Builds the visible faces' missing static-layer tiles at the current scale. True when it built any.
  bool buildFaceTiles(ui::TileAtlas& atlas) {
    if (!facesShown) return false;
    bool built = false;
    for (const Hosted& h : faces) {
      if (!h.face || !faceVisible(h)) continue;
      const Face& f = *h.face;
      const float sc = s() * h.scale;  // TX.resize
      const uint32_t layers = f.staticAt(sc) ? f.staticLayerCount() : 0;  // TX.panel-faces
      for (uint32_t layer = 0; layer < layers; ++layer) {
        if (f.dragging() && f.staticKey(layer) != 0) continue;
        ui::LayerTile& t = faceTiles[faceKey(f, layer, h.tileSalt)];
        if (t.scale == sc && (ui::layerReady(atlas, t) || t.failed)) continue;
        const ui::Vec2 ws = f.worldSize();
        ui::LayerTile fresh;
        if (ui::recordLayer(atlas, scratch, ws.x, ws.y, sc, [&](ui::FacePainter& p) { f.paintStatic(p, layer); }, fresh))
          ++stats.tilesBuilt;
        else
          ++stats.tileFailures;
        t = fresh;
        built = true;
      }
    }
    if (built) pruneFaceTiles();
    return built;
  }

  // AQ.6: the faces drawn without a tile of their scale, repainted from it now — those, not the whole canvas. (Not as the
  // tile holds it: a layer's shapes that overlap blend twice drawn directly, once in its tile.)
  void redrawFaces() {
    for (Hosted& h : faces) {
      if (!std::exchange(h.redraw, false) || !h.face || !faceVisible(h)) continue;
      const ui::Vec2 ws = h.face->worldSize();
      faceRects.assign(1, ui::Rect{0.0f, 0.0f, ws.x, ws.y});
      damageFaceRects(h, faceRects);
    }
  }

  // ---- TX.panel-faces: the faces' own clock and scale ----
  ui::Widget* hostWidget() noexcept override { return &self; }
  void faceNeedsUpdate(Face& /*f*/) noexcept override {
    if (pumpWanted) return;
    pumpWanted = true;
    self.requestFrame();
  }
  void wakePoll() noexcept override {  // AQ.9
    if (!pumpWanted) {
      pumpWanted = true;
      self.requestFrame();
    }
    if (faceTimer == 0) faceTimer = self.requestReadoutTimer();
  }
  // The face's device rect, damaged (clipped to the canvas).
  void damageFace(const Hosted& h) {
    ui::UiTree* tr = self.tree();
    if (tr == nullptr || !scene) return;
    SceneNode n = scene->nodes[h.node];
    n.x += shiftOf(h.node).x, n.y += shiftOf(h.node).y;  // TX.block-drag
    const ui::IRect cr = shownRect();
    const ui::Rect d{std::max(devX(n.x) - 4.0f, static_cast<float>(cr.x)), std::max(devY(n.y) - 4.0f, static_cast<float>(cr.y)),
                     std::min(devX(n.x + n.w) + 4.0f, static_cast<float>(cr.right())),
                     std::min(devY(n.y + n.h) + 4.0f, static_cast<float>(cr.bottom()))};
    if (d.x1 > d.x0 && d.y1 > d.y0) tr->damage().add(d);
  }
  // Runs every face's due work (Face::update) at the host tree's clock, damages the faces that changed, and arms the
  // next wake-up: a frame when one is due now, else one timer at the earliest Face::nextWake. Idle faces cost nothing.
  void pumpFaces() {
    pumpWanted = false;
    ui::UiTree* tr = self.tree();
    if (tr == nullptr) return;
    const double now = tr->now();
    double due = std::numeric_limits<double>::infinity();
    const uint64_t built = facesBuilt;
    for (size_t i = 0; i < faces.size(); ++i) {
      if (!faces[i].face) continue;
      const bool changed = faces[i].face->update(now);
      if (built != facesBuilt) {  // BR.B: a face's update rebuilt the faces: again next frame
        pumpWanted = true;
        self.requestFrame();
        return;
      }
      if (changed && facesShown && !scene->nodes[faces[i].node].hidden) {
        faceRects.clear();  // PX.4: a group panel's elements that moved; another face its whole rect
        if (faces[i].face->movedRects(faceRects)) damageFaceRects(faces[i], faceRects);
        else damageFace(faces[i]);
      }
      due = std::min(due, faces[i].face->nextWake());
    }
    if (due <= now) {
      pumpWanted = true;
      self.requestFrame();
    } else if (due < pumpDue || pumpTimer == 0) {
      if (pumpTimer != 0) self.cancelTimer(pumpTimer);
      pumpTimer = 0;
      pumpDue = due;
      if (due < std::numeric_limits<double>::infinity()) pumpTimer = self.requestTimer(due - now);
    }
  }
  // The zoom settled: visible faces rebuild what depends on the scale (a panel's layout). True when any did.
  bool prepareFaces() {
    if (!facesShown || !scene) return false;
    bool any = false;
    const uint64_t built = facesBuilt;
    for (size_t i = 0; i < faces.size() && built == facesBuilt; ++i) {
      Hosted& h = faces[i];
      const float sc = s() * h.scale;  // TX.resize
      if (!h.face || !faceVisible(h) || !h.face->needsPrepare(sc) || !h.face->prepare(sc)) continue;
      faceRects.clear();
      if (h.face->preparedRects(faceRects)) damageFaceRects(h, faceRects);  // AQ.6: what it changed, not the canvas
      else any = true;
    }
    return any || built != facesBuilt;
  }
  // The focused face's text acceptance mirrored on the canvas (the host tree sends text only to a text input).
  void syncTextInput() {
    const bool want = faceFocus >= 0 && static_cast<size_t>(faceFocus) < faces.size() && faces[static_cast<size_t>(faceFocus)].face->wantsText();
    self.setAcceptsTextInput(want);
  }
  // The key focus leaves face `i` (a press elsewhere, a new scene without it).
  void blurFace(int32_t i) {
    if (i < 0 || static_cast<size_t>(i) >= faces.size()) return;
    Face& f = *faces[static_cast<size_t>(i)].face;
    const bool popup = f.popupRect().has_value();
    f.focusLost();
    if (popup && !f.popupRect()) self.markDirty();  // TX.orbit-ports: its floating panel closed (a press elsewhere)
  }

  // ---- TX.cables: hanging cables ----
  struct CableRef {
    uint32_t wire = 0;
    uint32_t fromNode = UINT32_MAX, toNode = UINT32_MAX;  // the scene nodes of its ends (drag offsets, faces)
    Point2 restA, restB;  // the scene's ends (a control's centre at build time for a cable onto a control)
    float glow = 0.0f;    // 0 … 1, smoothed
    float glowShown = 0.0f;  // SW.P6: the glow it is painted with (thin cables, no flowing light: follows in steps)
    bool ortho = false;   // CB.1: an orthogonal cable (SceneWire::ortho)
    uint8_t level = 0;    // CB.2: the deeper of its ends' SceneNode::level
  };
  std::vector<CableRef> cables;  // sim index = cables index
  uint8_t maxLevel = 0;          // CB.2: the deepest SceneNode::level of the scene (0: one level, one pass)
  // ---- CB.1: orthogonal cables (pq/views/circuit/ortho.h) ----
  // Per cable (orthogonal ones): the user's offsets (the scene's; the segment being dragged: the drag's) and the lanes
  // the bundle pass gave it. The lanes are worked out when the scene arrives and on each move of a segment drag —
  // never per frame, and not while blocks are lifted (a lifted block's cables keep their lanes until the drop's scene).
  std::vector<OrthoRoute> orthoManual, orthoLane;
  std::vector<OrthoEnds> laneEnds;
  std::vector<OrthoRoute> laneManual, laneOut;
  std::vector<uint32_t> laneCable;
  OrthoLaneScratch laneScratch;
  uint64_t lanePasses = 0;
  uint32_t laneSkip = UINT32_MAX;  // relane leaves this cable out (where the others sit without the dragged one)
  struct RouteDrag {
    bool on = false;
    uint32_t cable = 0;
    uint8_t slot = kOrthoNone;
    bool vertical = false;
    std::vector<float> snaps;  // the places it snaps to (the other segments' ± a lane, its own automatic place)
  };
  RouteDrag routeDrag;
  struct HoverSeg {
    uint32_t wire = UINT32_MAX;
    uint8_t seg = 0, slot = kOrthoNone;
    bool operator==(const HoverSeg&) const = default;
  };
  HoverSeg hoverSeg;
  std::vector<int32_t> cableOf;  // per scene wire: its cable (−1: none)
  CableSim sim;
  double simLast = -1.0;              // the frame time of the last advance (−1: none since it woke)
  // TX.block-drag: blocks lifted by a host's drag (setNodeDrag) — drawn, hit and plugged at their place + dragOffset,
  // over the rest of the scene, while the scene still has them where they were. TX.drag-grow: and nodes shifted by it
  // (setNodeShift), each shift layer at its own offset.
  std::vector<uint32_t> dragNodes;    // sorted: setNodeDrag's nodes
  Point2 dragOffset{0.0f, 0.0f};
  std::vector<uint32_t> shiftNodes;   // sorted: setNodeShift's nodes
  std::vector<uint8_t> shiftLayer;    // per shiftNodes entry: its layer (0 …)
  std::vector<Point2> shiftOffsets;   // per shift layer
  static constexpr uint8_t kMixedLift = 0xFF;
  std::vector<uint8_t> liftNode;      // per scene node: its layer (0 in place, 1 lifted, kShiftLayer0 + k shifted; empty: none)
  std::vector<uint8_t> liftWire;      // per scene wire: 0 in place, the layer of both ends, kMixedLift: ends in different layers
  std::vector<uint32_t> liftSegs;     // the segments of the (non-cable) wires with both ends in one moved layer
  std::vector<uint32_t> liftHalf;     // the non-cable wires with ends in different layers (drawn as a Z between their ends)
  std::vector<ui::Rect> liftArea;     // world rects the moved parts cover in the scene (far chunks there: drawn directly)
  std::vector<uint32_t> passNodes;    // paint scratch: one layer's nodes
  // The paint pass: −1 everything (nothing moved), 0 the scene without the moved parts, k ≥ 1 the nodes of layer k only.
  int8_t paintPass = -1;
  bool anyLift() const noexcept { return !dragNodes.empty() || !shiftNodes.empty(); }
  // IS.7a: what is dragged is a copy: the nodes stand where they are, and the lifted pass alone draws them moved (with the
  // cables inside them).
  bool dragCopies = false;
  uint8_t layerOf(uint32_t v) const noexcept {
    const uint8_t k = v < liftNode.size() ? liftNode[v] : uint8_t{0};
    return k == 1 && dragCopies && paintPass != 1 ? uint8_t{0} : k;
  }
  bool lifted(uint32_t v) const noexcept { return layerOf(v) != 0; }  // moved by the drag (lifted or shifted)
  bool showNode(uint32_t v) const noexcept { return paintPass < 0 || layerOf(v) == static_cast<uint8_t>(paintPass); }
  // MX.11 (SceneNode::minZoom / boxZoom): a node too small on screen now to take the pointer, to be drawn in full.
  bool inert(uint32_t v) const noexcept { return scene && v < scene->nodes.size() && view.zoom < scene->nodes[v].minZoom; }
  bool boxed(uint32_t v) const noexcept { return scene && v < scene->nodes.size() && view.zoom < scene->nodes[v].boxZoom; }
  // BR.Y (SceneNode::sketchZoom): boxed and too small even for its sketch — the bare outline, no cables, no sockets.
  bool bare(uint32_t v) const noexcept { return boxed(v) && view.zoom < scene->nodes[v].sketchZoom; }
  // BR.Y: a sketch's text as fitted into its box at the last paint (by node; valid while the box and the text are the
  // same: a still view fits nothing — a paint is one cached run drawn).
  struct SketchFit {
    float w = -1.0f, h = -1.0f;
    uint32_t text = UINT32_MAX;
    float px = 0.0f;   // the size it is drawn at (device px; 0: no room)
    std::string cut;   // the text cut with "..." (empty: whole)
  };
  std::vector<SketchFit> sketchFits;
  // A boxed node (MX.11; nothing while it is under a device pixel): its outline, and from its sketchZoom on (BR.Y) the
  // box filled with its text fitted — the largest of 16, 13, 11, 9, 8 px (× the UI scale) whose line fits the box's width
  // and height, at 8 cut with "..." to the width; no text in a box too low for a line of 8.
  void boxOutline(ui::DrawList& dl, uint32_t v, Rgba col, const ui::Theme& th, ui::TextSystem* ts) {
    const SceneNode& n = scene->nodes[v];  // (a lifted pass shifts the view itself)
    const ui::Rect r{std::round(devX(n.x)), std::round(devY(n.y)), std::round(devX(n.x + n.w)), std::round(devY(n.y + n.h))};
    const float w = r.x1 - r.x0, h = r.y1 - r.y0;
    if (w < 2.0f || h < 2.0f) return;
    if (bare(v)) {
      dl.addRectStroke(r, col, 1.0f);
      return;
    }
    dl.addRectFilled(r, ui::lerp(th.circuit.background, th.face.body, 0.85f));
    dl.addRectStroke(r, col, 1.0f);
    if (n.sketch >= scene->strings.size()) return;
    const std::string& text = scene->strings[n.sketch];
    if (sketchFits.size() != scene->nodes.size()) sketchFits.assign(scene->nodes.size(), SketchFit{});
    SketchFit& f = sketchFits[v];
    ui::FacePainter p(dl, {{0.0f, 0.0f}, 1.0f});  // (device px; the text system caches its runs)
    p.setText(ts);
    if (f.w != w || f.h != h || f.text != n.sketch) {
      ++stats.sketchFits;
      f.w = w, f.h = h, f.text = n.sketch;
      f.px = 0.0f;
      f.cut.clear();
      const float us = uiScale(), avail = w - 6.0f * us;
      for (const float size : {16.0f, 13.0f, 11.0f, 9.0f, 8.0f}) {
        const float px = std::round(size * us);
        if (h < px + 2.0f * us) continue;
        if (p.textWidth(text, px) <= avail) {
          f.px = px;
          break;
        }
        if (size > 8.0f) continue;
        // The smallest still too wide: the longest start that fits with "..." (whole UTF-8 characters).
        size_t lo = 0, hi = text.size();
        std::string trial;
        auto fits = [&](size_t len) {
          while (len > 0 && len < text.size() && (static_cast<unsigned char>(text[len]) & 0xC0u) == 0x80u) --len;
          trial.assign(text, 0, len);
          while (!trial.empty() && trial.back() == ' ') trial.pop_back();
          trial += "...";
          return p.textWidth(trial, px) <= avail;
        };
        while (lo < hi) {
          const size_t mid = (lo + hi + 1) / 2;
          if (fits(mid)) lo = mid;
          else hi = mid - 1;
        }
        if (lo > 0 && fits(lo)) {
          f.px = px;
          f.cut = trial;
        }
      }
    }
    if (f.px > 0.0f) ++stats.sketchTexts;
    if (f.px > 0.0f)
      p.text({(r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f}, f.cut.empty() ? std::string_view(text) : std::string_view(f.cut), f.px,
             n.inactive ? ui::mulAlpha(th.face.value, 0.5f) : th.face.value);
  }
  bool showWire(uint32_t w) const noexcept {
    if (paintPass < 0 || liftWire.empty()) return paintPass <= 0;
    return liftWire[w] == static_cast<uint8_t>(paintPass) || (dragCopies && paintPass == 0 && liftWire[w] == 1);
  }
  Point2 layerOffset(uint8_t k) const noexcept {
    if (k == 0) return {0.0f, 0.0f};
    if (k == 1) return dragOffset;
    const size_t j = static_cast<size_t>(k - kShiftLayer0);
    return j < shiftOffsets.size() ? shiftOffsets[j] : Point2{0.0f, 0.0f};
  }
  Point2 shiftOf(uint32_t v) const noexcept { return layerOffset(layerOf(v)); }
  // The nodes of layer k (passNodes; 1: dragNodes).
  std::span<const uint32_t> nodesOfLayer(uint8_t k) {
    if (k == 1) return dragNodes;
    passNodes.clear();
    for (size_t i = 0; i < shiftNodes.size(); ++i)
      if (static_cast<uint8_t>(shiftLayer[i] + kShiftLayer0) == k) passNodes.push_back(shiftNodes[i]);
    return passNodes;
  }
  void clearLift() {
    dragCopies = false;
    dragNodes.clear();
    dragOffset = {0.0f, 0.0f};
    shiftNodes.clear();
    shiftLayer.clear();
    shiftOffsets.clear();
    liftNode.clear();
    liftWire.clear();
    liftSegs.clear();
    liftHalf.clear();
    liftArea.clear();
  }
  // The masks and areas for dragNodes and shiftNodes (new sets; the offsets alone change nothing here).
  void buildLift() {
    liftNode.assign(scene ? scene->nodes.size() : 0, 0);
    liftWire.assign(scene ? scene->wires.size() : 0, 0);
    liftSegs.clear();
    liftHalf.clear();
    liftArea.clear();
    if (!scene) return;
    const CircuitScene& sc = *scene;
    for (size_t i = 0; i < shiftNodes.size(); ++i)
      if (shiftNodes[i] < liftNode.size()) liftNode[shiftNodes[i]] = static_cast<uint8_t>(kShiftLayer0 + shiftLayer[i]);
    for (const uint32_t v : dragNodes)
      if (v < liftNode.size()) {
        liftNode[v] = 1;
        const SceneNode& n = sc.nodes[v];
        liftArea.push_back({n.x - 16.0f, n.y - 16.0f, n.x + n.w + 16.0f, n.y + n.h + 16.0f});
      }
    // A shift layer (many nodes: the bands under a growing one): one rect around it.
    for (uint8_t k = 0; k < shiftOffsets.size(); ++k) {
      bool any = false;
      ui::Rect r{};
      for (size_t i = 0; i < shiftNodes.size(); ++i) {
        if (shiftLayer[i] != k || shiftNodes[i] >= sc.nodes.size()) continue;
        const SceneNode& n = sc.nodes[shiftNodes[i]];
        const ui::Rect q{n.x - 16.0f, n.y - 16.0f, n.x + n.w + 16.0f, n.y + n.h + 16.0f};
        r = any ? ui::Rect{std::min(r.x0, q.x0), std::min(r.y0, q.y0), std::max(r.x1, q.x1), std::max(r.y1, q.y1)} : q;
        any = true;
      }
      if (any) liftArea.push_back(r);
    }
    for (uint32_t w = 0; w < sc.wires.size(); ++w) {
      const SceneWire& sw = sc.wires[w];
      const auto layerAt = [&](uint32_t v) { return v < liftNode.size() ? liftNode[v] : uint8_t{0}; };
      const uint8_t a = layerAt(wireEnd(sc, sw, false));
      const uint8_t b = layerAt(wireEnd(sc, sw, true));
      const uint8_t k = a == b ? a : dragCopies ? uint8_t{0} : kMixedLift;
      liftWire[w] = k;
      if (k == 0 || sw.hidden) continue;
      liftArea.push_back({sw.x0 - 8.0f, sw.y0 - 8.0f, sw.x1 + 8.0f, sw.y1 + 8.0f});
      if (!sw.cable && k == kMixedLift && sw.pointCount >= 2) liftHalf.push_back(w);
    }
    for (uint32_t i = 0; i < sc.segments.size(); ++i) {
      const uint8_t k = liftWire[sc.segments[i].wire];
      if (k != 0 && k != kMixedLift && !sc.wires[sc.segments[i].wire].cable) liftSegs.push_back(i);
    }
  }
  bool liftTouches(float x0, float y0, float x1, float y1) const noexcept {
    for (const ui::Rect& r : liftArea)
      if (r.x0 <= x1 && r.x1 >= x0 && r.y0 <= y1 && r.y1 >= y0) return true;
    return false;
  }
  uint32_t glowTimer = 0;
  double glowLast = -1.0;  // OP.2: the tree time of the last glow poll (−1: none since it stopped)
  bool glowAway = false;              // AU1225: the last poll saw that there is something to light, and nobody to see it: the next paint polls again
  bool glowWasLive = false;           // the last poll saw the sources live (one more poll after they stop)
  std::vector<uint32_t> glowWires;    // poll scratch
  std::vector<float> glowLevels;
  std::vector<uint32_t> movedScratch;
  // Hit-test grid over the cables' current bounds (rebuilt when the sim moved).
  static constexpr float kCableCell = 128.0f;
  uint64_t anchorsFrame = 0;          // the frame whose paint looked where all the controls are (followControls)
  ui::IRect anchorsClip{};            // … and the clip of its last pass
  mutable uint64_t cgVersion = ~0ull;
  mutable const CircuitScene* cgScene = nullptr;
  mutable float cgX0 = 0.0f, cgY0 = 0.0f;
  mutable uint32_t cgCols = 0, cgRows = 0;
  mutable std::vector<uint32_t> cgBegin, cgItems;
  // Paint scratch: the visible cables' device polylines (one flat buffer).
  struct CableDraw {
    uint32_t cable = 0, first = 0, count = 0;
    float w = 0.0f, plugA = 0.0f, plugB = 0.0f;  // TX.block-drag: tube and plug widths (device px) by its ends' scales
    Rgba col = 0;
    float alpha = 1.0f;
    float flip = 1.0f;  // the normals' sign: the highlight on the cable's upper side
    float glow = 0.0f;  // 0 … 1 (the loose cable: none)
    bool poly = false, sel = false, hov = false;
    bool marked = false;       // CD.1: markWire's
    uint8_t lanes = 0;  // FD.2: a lane cable's lane count (WireStyle::lanes)
    bool lanesStereo = false;  // SL.2: … of stereo lanes (WireStyle::lanesStereo)
    bool ortho = false;        // CB.1: an orthogonal cable (its normals are exact, its tube flat)
    float ref = 0.0f;          // CB.2: the width its detail goes by (a rope's own; an orthogonal cable's before the thinning)
    bool noPlugs = false;      // CB.2 (CableStage::Under): the tube only
    bool plugsOnly = false;    // CB.2 (CableStage::Over): an under-cable's plugs and end stretches (its points: the path's corners)
    bool showA = true, showB = true;  // … whose port no other block covers
    float corner = 0.0f;       // CB.2: an orthogonal cable's corner radius (device px)
  };
  std::vector<CableDraw> cdraw;
  std::vector<Vec2> cpts, cnrm;
  std::vector<float> carc, cfade;


  // Where cable c's ends are now: the scene's, a control's live anchor (its rim, toward the cable's source), the drag.
  void cableEnds(const CableRef& c, Point2& a, Point2& b) const {
    a = c.restA;
    b = c.restB;
    const SceneWire& sw = scene->wires[c.wire];
    // TX.orbit-ports: an end on an orbiting port is where the port is now (its slide, its block's drag offset).
    const int32_t oa = orbitAt(sw.fromPin), ob = orbitAt(sw.toPin);
    if (oa >= 0) a = orbitPos(orbits[static_cast<size_t>(oa)], true);
    if (ob >= 0) b = orbitPos(orbits[static_cast<size_t>(ob)], true);
    if (sw.control != UINT32_MAX && c.toNode != UINT32_MAX && faced(c.toNode)) {
      const Hosted& h = faces[static_cast<size_t>(faceOf[c.toNode])];  // (not made: the scene's end, the control's place)
      if (const std::optional<ControlAnchor> an = h.face ? h.face->controlAnchor(scene->strings[sw.control]) : std::nullopt) {
        const SceneNode& n = scene->nodes[c.toNode];
        const Point2 centre{n.x + an->at.x * h.scale, n.y + an->at.y * h.scale};
        const float dx = a.x - centre.x, dy = a.y - centre.y, len = std::sqrt(dx * dx + dy * dy);
        const float r = an->radius * h.scale;
        b = len > r + 1e-3f ? Point2{centre.x + dx / len * r, centre.y + dy / len * r} : centre;
      }
    }
    if (anyLift()) {
      if (oa < 0 && lifted(c.fromNode)) a = {a.x + shiftOf(c.fromNode).x, a.y + shiftOf(c.fromNode).y};
      if (ob < 0 && lifted(c.toNode)) b = {b.x + shiftOf(c.toNode).x, b.y + shiftOf(c.toNode).y};
    }
  }

  // Every cable onto a control to where that is now (onto its rest shape: a layout is no push, nothing swings); `clip`: only those whose
  // control is on a face in it.
  void followControls(const ui::IRect* clip) {
    bool moved = false;
    for (const uint32_t w : controlWires) {
      if (w >= cableOf.size() || cableOf[w] < 0) continue;
      const auto i = static_cast<uint32_t>(cableOf[w]);
      const CableRef& c = cables[i];
      if (clip != nullptr) {
        if (c.toNode == UINT32_MAX) continue;
        const SceneNode& n = scene->nodes[c.toNode];
        const Point2 o = shiftOf(c.toNode);
        if (devX(n.x + o.x + n.w) < static_cast<float>(clip->x) - 8.0f || devX(n.x + o.x) > static_cast<float>(clip->right()) + 8.0f ||
            devY(n.y + o.y + n.h) < static_cast<float>(clip->y) - 8.0f || devY(n.y + o.y) > static_cast<float>(clip->bottom()) + 8.0f)
          continue;
      }
      ++stats.anchorLooks;
      Point2 a, b;
      cableEnds(c, a, b);
      if (std::max({std::fabs(a.x - sim.endA(i).x), std::fabs(a.y - sim.endA(i).y), std::fabs(b.x - sim.endB(i).x),
                    std::fabs(b.y - sim.endB(i).y)}) < 1e-3f)
        continue;
      sim.setEnds(i, a, b, false);
      damageCable(i);
      moved = true;
    }
    if (moved) {
      cgVersion = ~0ull;
      self.requestFrame();
    }
  }

  // CB.1: orthogonal cable c's ends as they are now: where its ports are (cableEnds), the way they face (an orbiting
  // port: by where it sits now), its blocks' boxes where they are drawn (a lift's offset).
  OrthoEnds orthoNow(const CableRef& c) const {
    Point2 a, b;
    cableEnds(c, a, b);
    const SceneWire& sw = scene->wires[c.wire];
    OrthoEnds e = orthoEndsOf(*scene, sw, a, b, c.fromNode != UINT32_MAX ? shiftOf(c.fromNode) : Point2{}, c.toNode != UINT32_MAX ? shiftOf(c.toNode) : Point2{});
    if (const int32_t oa = orbitAt(sw.fromPin); oa >= 0) {
      const OrbitRef& o = orbits[static_cast<size_t>(oa)];
      e.da = orbitDir(scene->nodes[o.node].outline, o.cur, false);
    }
    if (const int32_t ob = orbitAt(sw.toPin); ob >= 0) {
      const OrbitRef& o = orbits[static_cast<size_t>(ob)];
      e.db = orbitDir(scene->nodes[o.node].outline, o.cur, true);
    }
    return e;
  }
  OrthoRoute orthoOffsets(uint32_t i) const noexcept {
    OrthoRoute r = i < orthoManual.size() ? orthoManual[i] : OrthoRoute{};
    if (i < orthoLane.size())
      for (uint8_t k = 0; k < kOrthoSlots; ++k) r.off[k] += orthoLane[i].off[k];
    return r;
  }
  // Cable i to where its ends are now (a rope: setEnds, swinging when `animate`; an orthogonal cable: its path, at
  // once). Returns whether it moved (the caller damages it).
  bool placeCable(uint32_t i, bool animate) {
    const CableRef& c = cables[i];
    if (c.ortho) return sim.setOrtho(i, orthoNow(c), orthoOffsets(i));
    Point2 a, b;
    cableEnds(c, a, b);
    const bool boxMoved = sim.setAround(i, aroundOf(c));  // CB.3: the block it goes round, where it is drawn now
    if (std::max({std::fabs(a.x - sim.endA(i).x), std::fabs(a.y - sim.endA(i).y), std::fabs(b.x - sim.endB(i).x),
                  std::fabs(b.y - sim.endB(i).y)}) < 1e-3f)
      return boxMoved;
    sim.setEnds(i, a, b, animate);
    return true;
  }
  // CB.3: a rope cable's source block's box as it is drawn now (its drag / lift offset); empty: none (no routing).
  CableBox aroundOf(const CableRef& c) const {
    if (c.ortho || !scene || c.fromNode >= scene->nodes.size()) return {};
    const SceneNode& n = scene->nodes[c.fromNode];
    const Point2 s = anyLift() && lifted(c.fromNode) ? shiftOf(c.fromNode) : Point2{};
    return {n.x + s.x, n.y + s.y, n.x + n.w + s.x, n.y + n.h + s.y};
  }
  // The bundle pass over the orthogonal cables as their ends are now (orthoLane), `pinned`: the dragged segment.
  void relane() {
    ++lanePasses;
    laneEnds.clear();
    laneManual.clear();
    laneCable.clear();
    uint32_t pin = UINT32_MAX;
    for (uint32_t i = 0; i < cables.size(); ++i) {
      if (!cables[i].ortho || i == laneSkip) continue;
      if (routeDrag.on && routeDrag.cable == i) pin = static_cast<uint32_t>(laneCable.size());
      laneCable.push_back(i);
      laneEnds.push_back(orthoNow(cables[i]));
      laneManual.push_back(orthoManual[i]);
    }
    orthoLane.assign(cables.size(), OrthoRoute{});
    if (laneCable.empty()) return;
    orthoLanes(laneEnds, laneManual, laneOut, laneScratch, pin, routeDrag.on ? routeDrag.slot : static_cast<uint8_t>(kOrthoNone));
    for (size_t k = 0; k < laneCable.size(); ++k) orthoLane[laneCable[k]] = laneOut[k];
  }
  // Every orthogonal cable onto its path for the offsets as they are (after relane / a drag's move); damages those
  // that changed.
  void placeOrthos() {
    bool any = false;
    for (uint32_t i = 0; i < cables.size(); ++i)
      if (cables[i].ortho && sim.setOrtho(i, orthoNow(cables[i]), orthoOffsets(i))) {
        damageCable(i);
        any = true;
      }
    if (any) cgVersion = ~0ull;
  }
  // The segment of orthogonal cable `wire` nearest world point w.
  CableSegment segmentOf(uint32_t wire, Point2 w) const {
    CableSegment out;
    if (wire >= cableOf.size() || cableOf[wire] < 0) return out;
    const auto i = static_cast<uint32_t>(cableOf[wire]);
    if (!cables[i].ortho) return out;
    const OrthoPath& path = sim.orthoPathOf(i);
    uint32_t seg = 0;
    (void)orthoDistance(path, w, &seg);
    out.wire = wire;
    out.seg = static_cast<uint8_t>(seg);
    out.slot = path.slotOf(seg);
    out.vertical = out.slot != kOrthoNone ? path.free[out.slot].vertical : path.p[seg].x == path.p[seg + 1].x;
    return out;
  }

  // ---- TX.orbit-ports: orbiting main ports (pq/views/circuit/orbit.h) ----
  // Every scene pin with ScenePin::orbit: its angle now (`cur`, drawn and plugged there) eases toward `target` (the
  // scene's settled angle, or the live solve while blocks are lifted). Only the ports whose cable ends moved are solved
  // again; frames run only while a port slides.
  struct OrbitRef {
    uint32_t pin = 0, node = 0;
    float cur = 0.0f, target = 0.0f;
    bool pinned = false;
    bool held = false;      // the host holds it at `heldAngle` (a port dragged along the edge: setPortAngle)
    float heldAngle = 0.0f;
    uint32_t firstEnd = 0, endCount = 0;  // into orbitEnds: the cables (cables[] index) that end on it
  };
  std::vector<OrbitRef> orbits;
  std::vector<int32_t> orbitOf;      // per scene pin: index into orbits, or -1
  std::vector<uint32_t> orbitEnds;   // per orbit, its cables
  std::vector<uint32_t> orbitLive;   // TX.block-drag: the nodes whose ports a lift moves (solved per move), sorted
  std::vector<Point2> orbitScratch, orbitFixed;
  std::vector<std::pair<uint64_t, float>> orbitWas;  // syncOrbits scratch
  double orbitLast = -1.0;
  bool orbitAnimated = true;         // follows setCablesAnimated (tests / goldens: at once)
  bool noGround = false;             // SS.2: setBare
  uint64_t orbitSolves = 0;
  std::shared_ptr<const CircuitScene> scene0;  // the scene the orbits were built for (their keys across a new one)

  int32_t orbitAt(uint32_t pin) const noexcept { return pin < orbitOf.size() ? orbitOf[pin] : -1; }
  // BR.J: the pins moved in device px (CircuitCanvas::onPinsMoved).
  void pinsMoved() const {
    if (self.onPinsMoved) self.onPinsMoved();
  }
  // MX.18: the least zoom a step reaches: the whole scene with a margin (half the zoom that fits it; at most 1).
  double zoomFloor() const noexcept {
    const ui::IRect& r = self.rect();
    if (!scene || r.empty()) return zoomMin;
    const double bw = std::max(1.0, static_cast<double>(scene->x1 - scene->x0)), bh = std::max(1.0, static_cast<double>(scene->y1 - scene->y0));
    const double lw = r.w / static_cast<double>(uiScale()), lh = r.h / static_cast<double>(uiScale());
    return std::max(zoomMin, std::min(1.0, 0.5 * std::min(lw / bw, lh / bh)));
  }
  // Where orbit o is drawn now (shifted: by its block's lift offset).
  Point2 orbitPos(const OrbitRef& o, bool shifted) const noexcept {
    const SceneNode& n = scene->nodes[o.node];
    const Point2 sh = shifted ? shiftOf(o.node) : Point2{0.0f, 0.0f};
    return orbitPoint(n.outline.shifted(sh.x, sh.y), o.cur, nodeScale(o.node));
  }
  // A scene pin where it is now (an orbiting one: on its outline; unshifted).
  Point2 pinXY(uint32_t p) const noexcept {
    const int32_t o = orbitAt(p);
    if (o >= 0) return orbitPos(orbits[static_cast<size_t>(o)], false);
    return {scene->pins[p].x, scene->pins[p].y};
  }
  bool orbitsMoving() const noexcept {
    for (const OrbitRef& o : orbits)
      if (o.cur != o.target) return true;
    return false;
  }

  // The scene's orbiting pins (a kept port, by its key, slides on from where it was drawn). Before syncCables.
  void syncOrbits() {
    orbitWas.clear();
    for (const OrbitRef& o : orbits)
      if (scene0 && o.pin < scene0->pins.size()) orbitWas.emplace_back(scene0->pins[o.pin].orbitKey, o.cur);
    std::sort(orbitWas.begin(), orbitWas.end());
    orbits.clear();
    orbitEnds.clear();
    orbitLive.clear();
    orbitOf.assign(scene ? scene->pins.size() : 0, -1);
    for (uint32_t p = 0; scene && p < scene->pins.size(); ++p) {
      const ScenePin& pin = scene->pins[p];
      if (!pin.orbit || pin.node >= scene->nodes.size() || !scene->nodes[pin.node].outline.valid() || scene->nodes[pin.node].hidden) continue;
      OrbitRef o;
      o.pin = p;
      o.node = pin.node;
      o.pinned = pin.pinned;
      o.target = o.cur = pin.angle;
      if (orbitAnimated && pin.orbitKey != 0) {
        const auto it = std::lower_bound(orbitWas.begin(), orbitWas.end(), pin.orbitKey,
                                         [](const std::pair<uint64_t, float>& a, uint64_t k) { return a.first < k; });
        if (it != orbitWas.end() && it->first == pin.orbitKey) o.cur = it->second;
      }
      orbitOf[p] = static_cast<int32_t>(orbits.size());
      orbits.push_back(o);
    }
    scene0 = scene;
    orbitLast = -1.0;
  }
  // BR.patch-io: the scene's sockets (ScenePin::socket) and the cable plugged into each (−1: none; its colour).
  struct SocketRef {
    uint32_t pin = 0;
    int32_t cable = -1;
  };
  std::vector<SocketRef> sockets;
  // After syncCables: each orbit's cables (BR.patch-io: and each socket's).
  void linkOrbits() {
    sockets.clear();
    for (uint32_t p = 0; scene && p < scene->pins.size(); ++p)
      if (scene->pins[p].socket != 0) sockets.push_back({p, -1});
    if (!sockets.empty())
      for (uint32_t i = 0; i < cables.size(); ++i) {
        const SceneWire& sw = scene->wires[cables[i].wire];
        for (const uint32_t p : {sw.fromPin, sw.toPin}) {
          const auto it = std::lower_bound(sockets.begin(), sockets.end(), p, [](const SocketRef& r, uint32_t v) { return r.pin < v; });
          if (it != sockets.end() && it->pin == p && it->cable < 0) it->cable = static_cast<int32_t>(i);
        }
      }
    orbitEnds.clear();
    for (OrbitRef& o : orbits) o.firstEnd = o.endCount = 0;
    for (uint32_t i = 0; i < cables.size(); ++i) {
      const SceneWire& sw = scene->wires[cables[i].wire];
      for (const uint32_t p : {sw.fromPin, sw.toPin})
        if (const int32_t o = orbitAt(p); o >= 0) ++orbits[static_cast<size_t>(o)].firstEnd;  // (a count first)
    }
    uint32_t at = 0;
    for (OrbitRef& o : orbits) {
      const uint32_t n = o.firstEnd;
      o.firstEnd = at;
      at += n;
    }
    orbitEnds.assign(at, 0);
    for (uint32_t i = 0; i < cables.size(); ++i) {
      const SceneWire& sw = scene->wires[cables[i].wire];
      for (const uint32_t p : {sw.fromPin, sw.toPin})
        if (const int32_t o = orbitAt(p); o >= 0) {
          OrbitRef& r = orbits[static_cast<size_t>(o)];
          orbitEnds[r.firstEnd + r.endCount++] = i;
        }
    }
    if (orbitsMoving()) self.requestFrame();
  }
  // Solves node v's orbiting ports again (the layout's rule, where the blocks are drawn now: lifted ones at their
  // offset): their targets. Returns whether one changed.
  bool solveNode(uint32_t v) {
    const SceneNode& n = scene->nodes[v];
    int32_t idx[2] = {-1, -1};  // input, output
    for (uint32_t k = 0; k < n.pinCount; ++k)
      if (const int32_t o = orbitAt(n.firstPin + k); o >= 0) idx[scene->pins[n.firstPin + k].input ? 0 : 1] = o;
    if (idx[0] < 0 && idx[1] < 0) return false;
    ++orbitSolves;
    const Point2 sh = shiftOf(v);
    const Outline ol = n.outline.shifted(sh.x, sh.y);
    orbitScratch.clear();
    orbitFixed.clear();
    size_t split[3] = {0, 0, 0};
    for (int k = 0; k < 2; ++k) {
      if (idx[k] >= 0) {
        const OrbitRef& o = orbits[static_cast<size_t>(idx[k])];
        // CB.1: a port with an orthogonal (signal) cable keeps its default side (an input left, an output right: the
        // cable leaves and arrives horizontally); only modulation ropes turn a port toward their other ends.
        bool quiet = false;
        for (uint32_t e = 0; e < o.endCount; ++e) quiet = quiet || cables[orbitEnds[o.firstEnd + e]].ortho;
        for (uint32_t e = 0; !quiet && e < o.endCount; ++e) {
          const CableRef& c = cables[orbitEnds[o.firstEnd + e]];
          const SceneWire& sw = scene->wires[c.wire];
          const bool fromHere = sw.fromPin == o.pin;
          const uint32_t other = fromHere ? sw.toPin : sw.fromPin;
          const uint32_t on = fromHere ? c.toNode : c.fromNode;
          const Point2 s2 = shiftOf(on);
          Point2 t = fromHere ? c.restB : c.restA;
          // The other end orbits too: toward its block's centre (as the layout does: no iteration between them).
          if (orbitAt(other) >= 0 && on < scene->nodes.size()) t = scene->nodes[on].outline.centre();
          orbitScratch.push_back({t.x + s2.x, t.y + s2.y});
        }
      }
      split[k + 1] = orbitScratch.size();
    }
    for (uint32_t k = 0; k < n.pinCount; ++k) {
      const ScenePin& pin = scene->pins[n.firstPin + k];
      if (pin.orbit || !pin.visible) continue;
      orbitFixed.push_back({pin.x + sh.x, pin.y + sh.y});
    }
    const std::span<const Point2> targets[2] = {std::span<const Point2>(orbitScratch.data() + split[0], split[1] - split[0]),
                                                std::span<const Point2>(orbitScratch.data() + split[1], split[2] - split[1])};
    bool on[2] = {false, false}, pinned[2] = {false, false};
    float angles[2] = {0.0f, 0.0f};
    for (int k = 0; k < 2; ++k) {
      on[k] = idx[k] >= 0;
      if (!on[k]) continue;
      const OrbitRef& o = orbits[static_cast<size_t>(idx[k])];
      pinned[k] = o.pinned || o.held;
      angles[k] = o.held ? o.heldAngle : scene->pins[o.pin].angle;
    }
    solveOrbits(ol, nodeScale(v), on, pinned, targets, orbitFixed, angles);
    bool changed = false;
    for (int k = 0; k < 2; ++k) {
      if (!on[k]) continue;
      OrbitRef& o = orbits[static_cast<size_t>(idx[k])];
      if (o.target == angles[k]) continue;
      o.target = angles[k];
      changed = true;
    }
    return changed;
  }
  // The nodes a lift moves the ports of: the lifted blocks' and those with a cable to one (orbitLive).
  void buildOrbitLive() {
    orbitLive.clear();
    if (orbits.empty() || !anyLift()) return;
    for (const OrbitRef& o : orbits) {
      bool touched = lifted(o.node);
      for (uint32_t e = 0; !touched && e < o.endCount; ++e) {
        const CableRef& c = cables[orbitEnds[o.firstEnd + e]];
        touched = lifted(c.fromNode) || lifted(c.toNode);
      }
      if (touched) orbitLive.push_back(o.node);
    }
    std::sort(orbitLive.begin(), orbitLive.end());
    orbitLive.erase(std::unique(orbitLive.begin(), orbitLive.end()), orbitLive.end());
  }
  // The ports of `nodes` toward their (new) targets: animated (frames run), or at once (orbitAnimated off). The caller
  // refreshes the cables' ends.
  void retarget(std::span<const uint32_t> nodes) {
    bool any = false;
    for (const uint32_t v : nodes) any = solveNode(v) || any;
    if (!any) return;
    if (orbitAnimated) {
      self.requestFrame();
      return;
    }
    for (OrbitRef& o : orbits)
      if (o.cur != o.target) {
        damagePort(o);
        o.cur = o.target;
        damagePort(o);
      }
    pinsMoved();
  }
  // Damages a port's drawn rect (with its glow) where it is now.
  void damagePort(const OrbitRef& o) {
    ui::UiTree* tr = self.tree();
    if (tr == nullptr || !scene) return;
    const Point2 p = orbitPos(o, true);
    const float r = (kOrbitPortR * 2.4f) * nodeScale(o.node) * s() + 3.0f * uiScale();
    const ui::IRect cr = shownRect();
    const ui::Rect d{std::max(devX(p.x) - r, static_cast<float>(cr.x)), std::max(devY(p.y) - r, static_cast<float>(cr.y)),
                     std::min(devX(p.x) + r, static_cast<float>(cr.right())), std::min(devY(p.y) + r, static_cast<float>(cr.bottom()))};
    if (d.x1 > d.x0 && d.y1 > d.y0) tr->damage().add(d);
  }
  // Advances the slides to frame time `now` (onFrame): the ports that moved, their cables' ends (they swing).
  void stepOrbits(double now) {
    if (!orbitsMoving()) {
      orbitLast = -1.0;
      return;
    }
    const double dt = orbitLast < 0.0 ? 1.0 / 60.0 : std::clamp(now - orbitLast, 0.0, 0.1);
    orbitLast = now;
    const float k = static_cast<float>(1.0 - std::exp(-dt / kOrbitEaseSeconds));
    for (OrbitRef& o : orbits) {
      if (o.cur == o.target) continue;
      damagePort(o);
      const float d = angleDelta(o.cur, o.target);
      o.cur = std::fabs(d) <= kOrbitSnap || lod() == Lod::Far ? o.target : wrapAngle(o.cur + d * k);
      if (std::fabs(angleDelta(o.cur, o.target)) <= kOrbitSnap) o.cur = o.target;
      damagePort(o);
    }
    refreshOrbitCables();
    pinsMoved();
    if (orbitsMoving()) self.requestFrame();
    else orbitLast = -1.0;
  }
  // The cables on orbiting ports to their ports' places now (a cable whose ends did not move is skipped).
  void refreshOrbitCables() {
    bool moved = false;
    for (const OrbitRef& o : orbits)
      for (uint32_t e = 0; e < o.endCount; ++e) {
        const uint32_t i = orbitEnds[o.firstEnd + e];
        if (!placeCable(i, sim.animated())) continue;
        damageCable(i);
        moved = true;
      }
    if (moved) {
      cgVersion = ~0ull;
      cableMoved();
    }
  }


  // The scene's cables into the sim (kept connections keep their motion and swing to new ends).
  void syncCables() {
    std::vector<std::pair<uint64_t, float>> glowOf;  // the glow carries over by connection
    for (uint32_t i = 0; i < cables.size() && i < sim.size(); ++i)
      if (cables[i].glow > 0.0f) glowOf.emplace_back(simKeys.size() > i ? simKeys[i] : 0, cables[i].glow);
    cables.clear();
    simKeys.clear();
    cableOf.assign(scene ? scene->wires.size() : 0, -1);
    maxLevel = 0;
    for (size_t v = 0; scene && v < scene->nodes.size(); ++v) maxLevel = std::max(maxLevel, scene->nodes[v].level);
    std::vector<CableSim::Spec> specs;
    for (uint32_t w = 0; scene && w < scene->wires.size(); ++w) {
      const SceneWire& sw = scene->wires[w];
      if (!sw.cable || sw.hidden || sw.pointCount < 2) continue;
      CableRef c;
      c.wire = w;
      c.restA = scene->points[sw.firstPoint];
      c.restB = scene->points[sw.firstPoint + sw.pointCount - 1];
      c.fromNode = wireEnd(*scene, sw, false);
      c.toNode = wireEnd(*scene, sw, true);
      c.ortho = sw.ortho;
      for (const uint32_t v : {c.fromNode, c.toNode})
        if (v < scene->nodes.size()) c.level = std::max(c.level, scene->nodes[v].level);
      CableSim::Spec sp;
      sp.ortho = sw.ortho;
      sp.key = sw.cableKey != 0 ? sw.cableKey : (0xC0FFEEull << 32 | w);
      sp.slack = sw.cableSlack;
      for (const auto& [k, g] : glowOf)
        if (k == sp.key) c.glow = c.glowShown = g;
      cableOf[w] = static_cast<int32_t>(cables.size());
      cableEnds(c, sp.a, sp.b);
      sp.around = aroundOf(c);  // CB.3
      specs.push_back(sp);
      simKeys.push_back(sp.key);
      cables.push_back(c);
    }
    // CB.1: the orthogonal cables' offsets (the scene's: a drag under way ends) and lanes, then their paths.
    routeDrag = {};
    hoverSeg = {};
    orthoManual.assign(cables.size(), OrthoRoute{});
    for (uint32_t i = 0; i < cables.size(); ++i)
      if (cables[i].ortho) orthoManual[i] = scene->wires[cables[i].wire].route;
    relane();
    for (uint32_t i = 0; i < cables.size(); ++i)
      if (cables[i].ortho) {
        specs[i].oe = orthoNow(cables[i]);
        specs[i].route = orthoOffsets(i);
      }
    sim.sync(specs);
    cgVersion = ~0ull;
    adoptLoose(loose[0]);  // (the other slots: when dropped, dropLooseCable)
    cableMoved();
  }
  std::vector<uint64_t> simKeys;  // per cable: its key

  // ---- TX.node-menu-fix1: the loose cable (a new connection being drawn out) ----
  // bug-wire-cut: kLooseSlots of them (a cut cable's two halves hang at once); each its own one-cable sim (key 1). Slot 0
  // is adopted by a new scene's cable whenever one fits (below); the others only when dropped (dropLooseCable), so a
  // half still hanging is never taken by the cable another half just made.
  struct Loose {
    CableSim sim;
    bool on = false, dropped = false, snap = false;
    WireStyle style{};
    double last = -1.0;           // the frame time of its last advance
    std::vector<uint64_t> base;   // sorted: the cables there were when it came out of its port (not "new")
  };
  std::array<Loose, kLooseSlots> loose;
  bool anyLoose() const noexcept {
    for (const Loose& l : loose)
      if (l.on) return true;
    return false;
  }
  void damageLoose(Loose& l) {
    if (!l.on || l.sim.size() == 0) return;
    const CableSim::Box &a = l.sim.previousBounds(0), &b = l.sim.bounds(0);
    const float extra = 2.0f / std::max(s(), 1e-3f);  // the snap halo
    damageCableBox({std::min(a.x0, b.x0) - extra, std::min(a.y0, b.y0) - extra, std::max(a.x1, b.x1) + extra, std::max(a.y1, b.y1) + extra});
  }
  void clearLoose(Loose& l) {
    if (!l.on) return;
    damageLoose(l);
    l.on = l.dropped = l.snap = false;
    l.sim.sync({});
    l.last = -1.0;
  }
  // A new scene: a NEW cable (none of the loose cable's base: a spawn's cable may first appear where its block was laid
  // out, and reach the drop point with the next scene, which places the block there) whose one end is where the loose
  // cable is plugged in (its port) and whose other end is nearest the loose cable's free end takes the loose cable's
  // motion (the dropped cable keeps swinging, no pop), and the loose cable goes. Within kLooseAdoptReach world units of
  // the free end (a spawned node's input is about a block's width from where the cable was dropped); none: it stays (on
  // the pointer, or dropped: it goes next frame).
  static constexpr float kLooseAdoptReach = 160.0f, kLoosePortReach = 24.0f;
  void adoptLoose(Loose& l) {
    if (!l.on || l.sim.size() == 0 || cables.empty()) return;
    const std::vector<uint64_t>& sortedOld = l.base;
    const Point2 port = l.sim.endA(0), free = l.sim.endB(0);
    uint32_t best = UINT32_MAX;
    bool bestRev = false;
    // BR.patch-io: a connection into or out of an opened group is drawn in stretches (frame socket to frame socket): the
    // loose cable's free end is where it was dropped, the stretch at its port ends on the frame. Failing a cable between
    // both ends (pass 0), the new one at its port nearest the drop (pass 1) takes the motion.
    for (int pass = 0; pass < 2 && best == UINT32_MAX; ++pass) {
      float bestD = pass == 0 ? kLooseAdoptReach + kLoosePortReach : std::numeric_limits<float>::max();
      for (uint32_t i = 0; i < cables.size(); ++i) {
        if (std::binary_search(sortedOld.begin(), sortedOld.end(), simKeys[i])) continue;  // not new
        const Point2 a = sim.endA(i), b = sim.endB(i);
        for (int rev = 0; rev < 2; ++rev) {
          const Point2 at = rev ? b : a, other = rev ? a : b;
          // From the loose cable's port (a control's rim moves with the cable's direction: a little reach).
          const float pd = std::hypot(at.x - port.x, at.y - port.y);
          if (pd > kLoosePortReach) continue;
          const float d = pd + std::hypot(other.x - free.x, other.y - free.y);
          if (d < bestD) best = i, bestRev = rev != 0, bestD = d;
        }
      }
    }
    if (best == UINT32_MAX) return;
    sim.adopt(best, l.sim, 0, bestRev);
    damageCable(best);
    clearLoose(l);
    cgVersion = ~0ull;
  }
  // Advances the loose cables (onFrame); a dropped one that nothing adopted goes.
  void stepLoose(double now) {
    for (Loose& l : loose) {
      if (!l.on) continue;
      if (l.dropped) {
        clearLoose(l);
        continue;
      }
      if (!l.sim.awake()) {
        l.last = -1.0;
        continue;
      }
      const double dt = l.last < 0.0 ? kCableStep : now - l.last;
      l.last = now;
      if (l.sim.advance(dt)) damageLoose(l);
      if (l.sim.awake()) self.requestFrame();
      else l.last = -1.0;
    }
  }

  // Ends may have moved (the sim woke): run frames (far: settled at once).
  void cableMoved() {
    if (!sim.awake()) return;
    if (lod() == Lod::Far) {
      sim.settle();
      return;
    }
    self.requestFrame();
  }

  // Tube width in device px at the current zoom.
  float leastCable = 1.25f;  // setLeastCable
  float cableWidth() const noexcept { return std::clamp(4.5f * s(), thinnest(), 12.0f * uiScale()); }
  float thinnest() const noexcept { return std::max(leastCable * uiScale(), 1.0f); }
  // IS.4: under the least width they fade instead.
  float cableFade() const noexcept { return leastCable < 1.25f ? std::clamp(std::sqrt(4.5f * s() / thinnest()), 0.3f, 1.0f) : 1.0f; }

  // A cable's damage rect for world box b (device px), padded by its shadow, plugs and glow.
  void damageCableBox(const CableSim::Box& b) {
    ui::UiTree* tr = self.tree();
    if (tr == nullptr) return;
    const float pad = 4.5f * cableWidth() + 6.0f;
    const ui::IRect cr = shownRect();
    const ui::Rect d{std::max(devX(b.x0) - pad, static_cast<float>(cr.x)), std::max(devY(b.y0) - pad, static_cast<float>(cr.y)),
                     std::min(devX(b.x1) + pad, static_cast<float>(cr.right())), std::min(devY(b.y1) + pad, static_cast<float>(cr.bottom()))};
    if (d.x1 > d.x0 && d.y1 > d.y0) tr->damage().add(d);
  }
  void damageCable(uint32_t i) {
    const CableSim::Box &a = sim.previousBounds(i), &b = sim.bounds(i);
    damageCableBox({std::min(a.x0, b.x0), std::min(a.y0, b.y0), std::max(a.x1, b.x1), std::max(a.y1, b.y1)});
  }
  // SW.P6: what a glow change repaints — the halo and the flowing light along the rope, nothing else of the cable — as a
  // few rects along it instead of its bounding box (a diagonal or sagging cable's box is mostly other things). Its
  // points in runs, each run's padded box at most kGlowRunWaste × the band it covers; Damage keeps them apart where
  // their union would cover much more. A cable in motion: its boxes (stepCables damages them as well).
  void damageGlow(uint32_t i) {
    ui::UiTree* tr = self.tree();
    if (tr == nullptr) return;
    if (sim.awake(i)) {
      damageCable(i);
      return;
    }
    // The halo's half width: 4.5 half-tubes + 2 px (paintCables) of the widest tube (a lane ribbon, kLaneCableWidth),
    // the spline's overshoot between points and anti-aliasing.
    const float us = uiScale();
    const float pad = 2.25f * kLaneCableWidth * std::max(cableWidth(), std::min(1.0f, us)) + 2.0f * us + 3.0f;
    const std::span<const Point2> P = sim.points(i);
    if (P.empty()) return;
    const ui::IRect cr = shownRect();
    auto flush = [&](float x0, float y0, float x1, float y1) {
      const ui::Rect d{std::max(x0 - pad, static_cast<float>(cr.x)), std::max(y0 - pad, static_cast<float>(cr.y)),
                       std::min(x1 + pad, static_cast<float>(cr.right())), std::min(y1 + pad, static_cast<float>(cr.bottom()))};
      if (d.x1 > d.x0 && d.y1 > d.y0) tr->damage().add(d);
    };
    float x0 = devX(P[0].x), y0 = devY(P[0].y), x1 = x0, y1 = y0, len = 0.0f;
    float px = x0, py = y0;
    for (size_t k = 1; k < P.size(); ++k) {
      const float x = devX(P[k].x), y = devY(P[k].y);
      const float seg = std::hypot(x - px, y - py);
      const float nx0 = std::min(x0, x), ny0 = std::min(y0, y), nx1 = std::max(x1, x), ny1 = std::max(y1, y);
      const float box = (nx1 - nx0 + 2.0f * pad) * (ny1 - ny0 + 2.0f * pad), band = (len + seg + 2.0f * pad) * 2.0f * pad;
      if (len > 0.0f && box > kGlowRunWaste * band) {  // this point starts the next run (which begins at the last one)
        flush(x0, y0, x1, y1);
        x0 = std::min(px, x), y0 = std::min(py, y), x1 = std::max(px, x), y1 = std::max(py, y);
        len = seg;
      } else {
        x0 = nx0, y0 = ny0, x1 = nx1, y1 = ny1;
        len += seg;
      }
      px = x, py = y;
    }
    flush(x0, y0, x1, y1);
  }

  // Moves the ends of the cables whose ends changed (a drag offset, an anchor); damages and wakes them. `animate`
  // false: onto their new rest shapes at once.
  void refreshCableEnds(bool animate) {
    bool any = false;
    for (uint32_t i = 0; i < cables.size(); ++i) {
      if (!placeCable(i, animate)) continue;
      damageCable(i);
      any = true;
    }
    if (any) {
      cgVersion = ~0ull;
      cableMoved();
    }
  }

  // Advances the motion to frame time `now` (onFrame); damages what moved.
  void stepCables(double now) {
    if (!sim.awake()) {
      simLast = -1.0;
      return;
    }
    if (lod() == Lod::Far) {  // far: no motion (the chunks show the rest shapes)
      for (uint32_t i = 0; i < cables.size(); ++i)
        if (sim.awake(i)) damageCable(i);
      sim.settle();
      simLast = -1.0;
      return;
    }
    const double dt = simLast < 0.0 ? kCableStep : now - simLast;
    simLast = now;
    movedScratch.clear();
    for (uint32_t i = 0; i < cables.size(); ++i)
      if (sim.awake(i)) movedScratch.push_back(i);
    if (sim.advance(dt))
      for (const uint32_t i : movedScratch) damageCable(i);
    if (sim.awake()) self.requestFrame();
    else simLast = -1.0;
  }

  // ---- glow ----
  // On the readout grid (OP.2) while the sources are live (and once after): the visible cables' levels, smoothed; glowing cables repaint
  // (their light flows), silent ones do not; nothing visible to light: no poll.
  void pollCables() {
    ++stats.cableGlowPolls;
    const bool live = self.cableSignalLive ? self.cableSignalLive() : false;
    const bool away = shownRect().empty(), visible = !away && lod() != Lod::Far && scene != nullptr;
    glowWires.clear();
    if (visible && self.cableLevels) {
      const ui::IRect r = self.rect();
      const Point2 w0 = self.toWorld({static_cast<float>(r.x), static_cast<float>(r.y)});
      const Point2 w1 = self.toWorld({static_cast<float>(r.right()), static_cast<float>(r.bottom())});
      const float pad = 8.0f / std::max(s(), 1e-3f);
      for (uint32_t i = 0; i < cables.size(); ++i) {
        const CableSim::Box& b = sim.bounds(i);
        if (bare(cables[i].fromNode) || bare(cables[i].toNode)) continue;  // MX.11: not drawn (BR.Y: a sketch's are)
        if (b.x1 >= w0.x - pad && b.x0 <= w1.x + pad && b.y1 >= w0.y - pad && b.y0 <= w1.y + pad) glowWires.push_back(cables[i].wire);
      }
    }
    glowLevels.assign(glowWires.size(), 0.0f);
    // OP.2: the release is per second, not per poll (×0.78 every 1/30 s as before: the same fall at 30 and 60 Hz).
    const double glowNow = self.tree() != nullptr ? self.tree()->now() : 0.0;
    const double glowDt = glowLast < 0.0 ? 1.0 / 30.0 : std::clamp(glowNow - glowLast, 0.0, 0.25);
    glowLast = glowNow;
    const float release = static_cast<float>(std::pow(0.78, glowDt * 30.0));
    if (!glowWires.empty() && (live || glowWasLive)) self.cableLevels(glowWires, glowLevels);
    bool glowing = false;
    size_t k = 0;
    // A lit cable with flowing light (paintCables: 3 px and wider) repaints at every poll; a thinner one only shows its
    // halo's level, repainted when that moved a visible step (SW.P6: kGlowStep) or went out.
    const bool flows = cableWidth() >= 3.0f;
    for (uint32_t i = 0; i < cables.size(); ++i) {
      CableRef& c = cables[i];
      float target = 0.0f;
      if (k < glowWires.size() && glowWires[k] == c.wire) target = std::clamp(glowLevels[k++], 0.0f, 1.0f);
      c.glow = target >= c.glow ? target : c.glow * release;  // fast attack, ≈ 130 ms release
      if (c.glow < 0.01f) c.glow = 0.0f;
      if ((c.glow > 0.0f || c.glowShown > 0.0f) && (flows || c.glow == 0.0f || std::fabs(c.glow - c.glowShown) >= kGlowStep)) {
        c.glowShown = c.glow;
        damageGlow(i);
      }
      glowing = glowing || c.glow > 0.0f;
    }
    const bool again = visible && (live || glowing);
    glowAway = away && (live || glowing);
    glowWasLive = live;
    if (!again) glowLast = -1.0;
    if (again && glowTimer == 0) glowTimer = self.requestReadoutTimer();
  }

  // ---- hit testing ----
  void buildCableGrid() const {
    if (cgVersion == sim.version() && cgScene == scene.get()) return;
    cgVersion = sim.version();
    cgScene = scene.get();
    cgBegin.clear();
    cgItems.clear();
    cgCols = cgRows = 0;
    if (cables.empty()) return;
    CableSim::Box all = sim.bounds(0);
    for (uint32_t i = 1; i < cables.size(); ++i) {
      const CableSim::Box& b = sim.bounds(i);
      all.x0 = std::min(all.x0, b.x0), all.y0 = std::min(all.y0, b.y0), all.x1 = std::max(all.x1, b.x1), all.y1 = std::max(all.y1, b.y1);
    }
    cgX0 = all.x0 - 16.0f;
    cgY0 = all.y0 - 16.0f;
    cgCols = std::max<uint32_t>(1, static_cast<uint32_t>(std::ceil((all.x1 + 16.0f - cgX0) / kCableCell)));
    cgRows = std::max<uint32_t>(1, static_cast<uint32_t>(std::ceil((all.y1 + 16.0f - cgY0) / kCableCell)));
    const uint32_t cells = cgCols * cgRows;
    cgBegin.assign(cells + 1, 0);
    auto range = [&](const CableSim::Box& b, uint32_t& c0, uint32_t& r0, uint32_t& c1, uint32_t& r1) {
      auto cl = [](float v, uint32_t n) { return static_cast<uint32_t>(std::clamp(v, 0.0f, static_cast<float>(n - 1))); };
      c0 = cl((b.x0 - 8.0f - cgX0) / kCableCell, cgCols), c1 = cl((b.x1 + 8.0f - cgX0) / kCableCell, cgCols);
      r0 = cl((b.y0 - 8.0f - cgY0) / kCableCell, cgRows), r1 = cl((b.y1 + 8.0f - cgY0) / kCableCell, cgRows);
    };
    for (int pass = 0; pass < 2; ++pass) {
      std::vector<uint32_t> cursor;
      if (pass == 1) {
        for (uint32_t c = 0; c < cells; ++c) cgBegin[c + 1] += cgBegin[c];
        cgItems.resize(cgBegin[cells]);
        cursor.assign(cgBegin.begin(), cgBegin.end() - 1);
      }
      for (uint32_t i = 0; i < cables.size(); ++i) {
        uint32_t c0, r0, c1, r1;
        range(sim.bounds(i), c0, r0, c1, r1);
        for (uint32_t r = r0; r <= r1; ++r)
          for (uint32_t c = c0; c <= c1; ++c) {
            const uint32_t cell = r * cgCols + c;
            if (pass == 0) ++cgBegin[cell + 1];
            else cgItems[cursor[cell]++] = i;
          }
      }
    }
  }

  // The cable nearest world point w within `reach` (world units, < 8) of its rope — or, endsOnly, of one of its ends —
  // as its scene wire; UINT32_MAX: none. `dist` receives the distance.
  uint32_t cableAt(Point2 w, float reach, bool endsOnly, float& dist) const {
    dist = reach;
    buildCableGrid();
    if (cgCols == 0) return UINT32_MAX;
    const auto cx = static_cast<int64_t>(std::floor((w.x - cgX0) / kCableCell));
    const auto cy = static_cast<int64_t>(std::floor((w.y - cgY0) / kCableCell));
    if (cx < 0 || cy < 0 || cx >= static_cast<int64_t>(cgCols) || cy >= static_cast<int64_t>(cgRows)) return UINT32_MAX;
    const uint32_t cell = static_cast<uint32_t>(cy) * cgCols + static_cast<uint32_t>(cx);
    uint32_t best = UINT32_MAX;
    for (uint32_t k = cgBegin[cell]; k < cgBegin[cell + 1]; ++k) {
      const uint32_t i = cgItems[k];
      if (inert(cables[i].fromNode) || inert(cables[i].toNode)) continue;  // MX.11: too small to take the pointer
      const CableSim::Box& b = sim.bounds(i);
      if (w.x < b.x0 - reach || w.x > b.x1 + reach || w.y < b.y0 - reach || w.y > b.y1 + reach) continue;
      const std::span<const Point2> p = sim.points(i);
      // CB.2: a signal cable lies under the blocks: where one covers the pointer, the press is the block's (its own
      // end blocks do not cover its ends, nor the stretch that runs over them to a jack on their face).
      const bool under = cableUnder(i);
      if (endsOnly) {
        for (int end = 0; end < 2; ++end) {
          const Point2 e = end == 0 ? p.front() : p.back();
          const float d = std::hypot(w.x - e.x, w.y - e.y);
          if (d <= dist && !(under && cableCovered(i, w, end == 0, end == 1))) dist = d, best = cables[i].wire;
        }
        continue;
      }
      for (size_t j = 0; j + 1 < p.size(); ++j) {
        const float ex = p[j + 1].x - p[j].x, ey = p[j + 1].y - p[j].y;
        const float len2 = ex * ex + ey * ey;
        const float t = len2 > 0.0f ? std::clamp(((w.x - p[j].x) * ex + (w.y - p[j].y) * ey) / len2, 0.0f, 1.0f) : 0.0f;
        const Point2 q{p[j].x + ex * t, p[j].y + ey * t};
        const float d = std::hypot(w.x - q.x, w.y - q.y);
        if (d > dist) continue;
        if (under) {
          const float plug = plugReach();
          bool ownA = std::hypot(q.x - p.front().x, q.y - p.front().y) <= plug, ownB = std::hypot(q.x - p.back().x, q.y - p.back().y) <= plug;
          ownA = ownA || endStub(i, false, j, q);
          ownB = ownB || endStub(i, true, j, q);
          if (cableCovered(i, w, ownA, ownB)) continue;
        }
        dist = d, best = cables[i].wire;
      }
    }
    return best;
  }

  // ---- CB.2: signal cables under the blocks ----
  // Cable i is drawn under the blocks of its level (an orthogonal cable; not the one whose segment is being dragged,
  // nor one moving with lifted blocks: what the user holds stays on top).
  bool cableUnder(uint32_t i) const noexcept {
    const CableRef& c = cables[i];
    return c.ortho && !(routeDrag.on && routeDrag.cable == i) && !(c.wire < liftWire.size() && liftWire[c.wire] != 0 && !dragCopies);
  }
  // Whether a block drawn over cable i covers world point w: a visible block of the cable's level or deeper (not one
  // being dragged: it is over everything, and what it is dragged onto still finds the cable). `ownA` / `ownB`: its
  // source / target block does not count (the point is at that end).
  bool cableCovered(uint32_t i, Point2 w, bool ownA, bool ownB) const;
  // Whether point q on segment j of cable i lies on the stretch that runs over its own end block from that end (a port
  // on a jack inside the block's face: the cable crosses the face to it, drawn over it).
  bool endStub(uint32_t i, bool atB, size_t j, Point2 q) const {
    const CableRef& c = cables[i];
    const uint32_t v = atB ? c.toNode : c.fromNode;
    if (v >= scene->nodes.size()) return false;
    const SceneNode& n = scene->nodes[v];
    if (n.hidden || n.w <= 0.0f || n.h <= 0.0f) return false;
    const Point2 o = shiftOf(v);
    auto in = [&](Point2 t) { return t.x >= n.x + o.x - 0.5f && t.x <= n.x + n.w + o.x + 0.5f && t.y >= n.y + o.y - 0.5f && t.y <= n.y + n.h + o.y + 0.5f; };
    if (!in(q)) return false;
    const std::span<const Point2> p = sim.points(i);
    if (atB) {
      for (size_t k = j + 1; k < p.size(); ++k)
        if (!in(p[k])) return false;
    } else {
      for (size_t k = 0; k <= j; ++k)
        if (!in(p[k])) return false;
    }
    return true;
  }

  // MX.24: whether world point w (on scene node `node`, unshifted) is on a part of its face — a round block's face may
  // reach past its outline (the round Math face's equation label over its circle).
  bool facePart(uint32_t node, Point2 w) const {
    if (!facesShown || node >= faceOf.size() || faceOf[node] < 0) return false;
    const Hosted& h = faces[static_cast<size_t>(faceOf[node])];
    if (ensureFace(static_cast<size_t>(&h - faces.data())) == nullptr) return false;
    return h.face->hitTest(localOf(h, w), s() * h.scale) >= 0;
  }
  // Whether device point d is on a face's control (a press there goes to it; cables there yield but for their ends).
  bool onFaceControl(Vec2 d) const {
    const int32_t i = faceUnder(d);
    if (i < 0 || lifted(faces[static_cast<size_t>(i)].node)) return false;  // TX.block-drag: a lifted face is being moved
    const Hosted& h = faces[static_cast<size_t>(i)];
    return h.face->hitTest(localOf(h, self.toWorld(d)), s() * h.scale) >= 0;
  }
  // BR21.D: whether device point d is on a face's PARAM control (Face::paramAt: a knob, a slider, a value box — what a
  // cable plugs into): a modulated control stays a control, so the plug of the cable driving it (drawn on it) yields to
  // it there — a press turns the control, never picks the plug or drags the block (ticket 2026-12-21_08-09-44).
  bool onFaceParam(Vec2 d) const {
    if (!facesShown) return false;
    const int32_t i = faceUnder(d);
    if (i < 0 || lifted(faces[static_cast<size_t>(i)].node)) return false;
    const Hosted& h = faces[static_cast<size_t>(i)];
    return !h.face->paramAt(localOf(h, self.toWorld(d))).empty();
  }
  // The hit radii (world units): the rope (4 px, or the tube's half width and a pixel), a plug.
  float cableReach() const noexcept { return std::max(4.0f * uiScale(), 0.5f * cableWidth() + uiScale()) / s(); }
  float plugReach() const noexcept { return std::max(6.0f * uiScale(), 1.3f * cableWidth()) / s(); }
  // A cable's end (its plug) under device point d: the scene wire, UINT32_MAX: none.
  uint32_t cableEndAt(Vec2 d) const {
    if (cables.empty() || lod() == Lod::Far || !self.rect().contains(d)) return UINT32_MAX;
    float dist = 0.0f;
    return cableAt(self.toWorld(d), plugReach(), true, dist);
  }

  // `which`: −1 every cable, 0 those not touching a lifted block, 1 those that do (and the loose cable).
  // CB.2: `stage` — All: every picked cable in full, over what is drawn so far (the lifted pass). Under: the signal
  // cables of `level` that lie under the blocks (cableUnder), without their plugs — before that level's blocks. Over:
  // the rest after the blocks (the ropes, the loose cable, a cable being dragged) and the under-cables' plugs and the
  // stretches that run over their own end blocks.
  enum class CableStage : uint8_t { All, Under, Over };
  void paintCables(ui::PaintContext& ctx, Point2 w0, Point2 w1, int8_t which = -1, CableStage stage = CableStage::All, uint8_t level = 0);
  void paintCurve(ui::PaintContext& ctx, const SceneWire& sw, Rgba col, const ui::IRect& clip);  // IS.4: SceneWire::curve
  // TX.orbit-ports: the orbiting ports of the pass's nodes (showNode) — an input a hollow ring, an output a filled disc
  // with a bright core and a soft glow, the same size (the block's scale), in their cables' colour.
  void paintPorts(ui::PaintContext& ctx, Point2 w0, Point2 w1);
  // TX.orbit-ports: the faces' floating panels (Face::popupRect), last.
  void paintPopups(ui::PaintContext& ctx);
  // The face whose floating panel is under device point d (-1: none).
  int32_t popupUnder(Vec2 d) const noexcept {
    if (!facesShown || !scene || !self.rect().contains(d)) return -1;
    const Point2 w = self.toWorld(d);
    for (size_t i = faces.size(); i-- > 0;) {
      const std::optional<ui::Rect> r = faces[i].face ? faces[i].face->popupRect() : std::nullopt;
      if (!r || scene->nodes[faces[i].node].hidden) continue;
      const ui::Vec2 l = localOf(faces[i], w);
      if (l.x >= r->x0 && l.x <= r->x1 && l.y >= r->y0 && l.y <= r->y1) return static_cast<int32_t>(i);
    }
    return -1;
  }
  // TX.block-drag: a node's scale for the cables' plugs on it (1: none).
  float nodeScale(uint32_t v) const noexcept {
    return scene && v < scene->nodes.size() && scene->nodes[v].scale > 0.0f ? scene->nodes[v].scale : 1.0f;
  }

  explicit Impl(CircuitCanvas& c) : self(c) {}

  float uiScale() const noexcept { return self.tree() ? self.tree()->scale() : 1.0f; }
  float s() const noexcept { return static_cast<float>(view.zoom) * uiScale(); }
  float devX(float wx) const noexcept {
    return static_cast<float>(self.rect().x) + static_cast<float>((static_cast<double>(wx) - view.x) * view.zoom) * uiScale();
  }
  float devY(float wy) const noexcept {
    return static_cast<float>(self.rect().y) + static_cast<float>((static_cast<double>(wy) - view.y) * view.zoom) * uiScale();
  }
  Lod lod() const noexcept {
    if (view.zoom < kFarZoom) return farOff ? Lod::Mid : Lod::Far;
    return view.zoom < kNearZoom ? Lod::Mid : Lod::Near;
  }

  void resetSelectionFlags() {
    const size_t nn = scene ? scene->nodes.size() : 0, nw = scene ? scene->wires.size() : 0;
    nodeSel.assign(nn, 0);
    wireSel.assign(nw, 0);
    if (wireLit.size() != nw) wireLit.assign(nw, 0);
    for (uint32_t v : selection.nodes)
      if (v < nn) nodeSel[v] = 1;
    for (uint32_t w : selection.wires)
      if (w < nw) wireSel[w] = 1;
    nodeStamp.assign(nn, 0);
    segStamp.assign(scene ? scene->segments.size() : 0, 0);
  }

  void selectionChanged() {
    resetSelectionFlags();
    self.markDirty();
    if (self.onSelectionChanged) self.onSelectionChanged();
  }

  void fit() {
    const ui::IRect& r = self.rect();
    if (!scene || r.empty()) {
      fitPending = true;
      return;
    }
    fitPending = false;
    const double margin = 24.0;
    const double bw = static_cast<double>(scene->x1 - scene->x0) + 2 * margin, bh = static_cast<double>(scene->y1 - scene->y0) + 2 * margin;
    const double lw = r.w / static_cast<double>(uiScale()), lh = r.h / static_cast<double>(uiScale());
    double z = std::min(lw / std::max(bw, 1.0), lh / std::max(bh, 1.0));
    z = std::clamp(z, kMinZoom, 2.0);
    view.x = static_cast<double>(scene->x0 + scene->x1) * 0.5 - lw / z * 0.5;
    view.y = static_cast<double>(scene->y0 + scene->y1) * 0.5 - lh / z * 0.5;
    if (fitLeft) view.x = std::min(view.x, static_cast<double>(scene->x0) - margin);
    // M4 review M15: a patch opened (not F) never opens below the zoom where names show: too large to fit, it opens
    // at the Near zoom on its outputs (the right edge, vertically on the output terminals), as a schematic is read.
    if (fitReadable && z < kNearZoom) {
      z = kNearZoom;
      float oy0 = scene->y1, oy1 = scene->y0;
      for (const SceneNode& n : scene->nodes)
        if (scene->specs[n.spec].symbol == Symbol::Output || scene->specs[n.spec].symbol == Symbol::Export) {
          oy0 = std::min(oy0, n.y);
          oy1 = std::max(oy1, n.y + n.h);
        }
      const double cy = oy1 >= oy0 ? 0.5 * static_cast<double>(oy0 + oy1) : 0.5 * static_cast<double>(scene->y0 + scene->y1);
      view.x = static_cast<double>(scene->x1) + margin - lw / z;
      if (bh * z <= lh) view.y = static_cast<double>(scene->y0 + scene->y1) * 0.5 - lh / z * 0.5;  // fits: centred
      else
        view.y = std::clamp(cy - lh / z * 0.5, static_cast<double>(scene->y0) - margin,
                            std::max(static_cast<double>(scene->y0) - margin, static_cast<double>(scene->y1) + margin - lh / z));
    }
    fitReadable = false;
    view.zoom = z;
    self.markDirty();
    pinsMoved();
  }

  void setZooming(bool on) {
    if (std::exchange(zooming, on) != on && self.onZooming) self.onZooming(on);
  }
  void zoomed() {
    setZooming(true);
    if (settleTimer) self.cancelTimer(settleTimer);
    settleTimer = self.requestTimer(kZoomSettleSeconds);
    self.markDirty();
  }

  // ---- visibility -------------------------------------------------------------------------------------------------
  // The nodes and segments whose boxes meet the world rect, each once.
  void collectVisible(float wx0, float wy0, float wx1, float wy1) {
    visNodes.clear();
    visSegs.clear();
    boxNodes.clear();
    const CircuitScene& sc = *scene;
    const SpatialGrid& g = sc.grid;
    uint32_t c0, r0, c1, r1;
    g.cellRange(wx0, wy0, wx1, wy1, c0, r0, c1, r1);
    const uint64_t cells = static_cast<uint64_t>(c1 - c0 + 1) * (r1 - r0 + 1);
    auto nodeIn = [&](uint32_t i) {
      const SceneNode& n = sc.nodes[i];
      return n.x <= wx1 && n.x + n.w >= wx0 && n.y - 12.0f <= wy1 && n.y + n.h >= wy0;
    };
    auto segIn = [&](uint32_t i) {
      const Point2 a = sc.points[sc.segments[i].point], b = sc.points[sc.segments[i].point + 1];
      return std::min(a.x, b.x) <= wx1 && std::max(a.x, b.x) >= wx0 && std::min(a.y, b.y) <= wy1 && std::max(a.y, b.y) >= wy0;
    };
    if (cells * 2 >= static_cast<uint64_t>(g.cols) * g.rows) {  // most of the scene: a linear pass, no dedupe
      for (uint32_t i = 0; i < sc.nodes.size(); ++i)
        if (!sc.nodes[i].hidden && nodeIn(i)) (boxed(i) ? boxNodes : visNodes).push_back(i);
      for (uint32_t i = 0; i < sc.segments.size(); ++i)
        if (segIn(i)) visSegs.push_back(i);
      return;
    }
    if (++stamp == 0) {
      std::fill(nodeStamp.begin(), nodeStamp.end(), 0);
      std::fill(segStamp.begin(), segStamp.end(), 0);
      stamp = 1;
    }
    for (uint32_t r = r0; r <= r1; ++r)
      for (uint32_t c = c0; c <= c1; ++c) {
        const uint32_t cell = r * g.cols + c;
        for (uint32_t k = g.nodeBegin[cell]; k < g.nodeBegin[cell + 1]; ++k) {
          const uint32_t i = g.nodeItems[k];
          if (nodeStamp[i] == stamp) continue;
          nodeStamp[i] = stamp;
          if (!sc.nodes[i].hidden && nodeIn(i)) (boxed(i) ? boxNodes : visNodes).push_back(i);  // (BR.patch-io: a body-less node's sockets are in the grid)
        }
        for (uint32_t k = g.segBegin[cell]; k < g.segBegin[cell + 1]; ++k) {
          const uint32_t i = g.segItems[k];
          if (segStamp[i] == stamp) continue;
          segStamp[i] = stamp;
          if (segIn(i)) visSegs.push_back(i);
        }
      }
    // Paint order independent of the cell walk (partial repaints equal full ones).
    std::sort(visNodes.begin(), visNodes.end());
    std::sort(visSegs.begin(), visSegs.end());
    std::sort(boxNodes.begin(), boxNodes.end());
  }

  // ---- tiles ------------------------------------------------------------------------------------------------------
  float tileMargin(float scale) const noexcept { return std::ceil(strokeWidth(scale) * 0.5f + ui::kSmoothFeather + 1.0f); }

  // Rasterises both layers of `spec`'s body at `scale` into new tiles. False when the atlas has no room.
  bool buildTile(ui::TileAtlas& atlas, const SymbolSpec& spec, float scale, BodyTile& out) {
    const float m = tileMargin(scale);
    const uint32_t tw = static_cast<uint32_t>(std::ceil(spec.w * scale + 2.0f * m));
    const uint32_t th = static_cast<uint32_t>(std::ceil(spec.h * scale + 2.0f * m));
    if (tw > atlas.maxTileSize() || th > atlas.maxTileSize()) return false;
    BodyTile t;
    t.scale = scale;
    t.margin = m;
    for (int layer = 0; layer < 2; ++layer) {
      ui::TileAtlas::Tile& tile = layer == 0 ? t.fill : t.stroke;
      if (!atlas.allocate(tw, th, tile)) return false;
      scratch.reset(tw, th);
      paintBody(scratch, spec, {m, m}, scale, layer == 0 ? Layer::Fill : Layer::Stroke, ui::rgba(255, 255, 255));
      uint8_t* dst = atlas.write(tile);
      if (!dst) return false;
      const uint32_t pitch = ui::TileAtlas::rowPitch(tile);
      ui::rasterizeCoverage(scratch, dst + pitch + 1, tw, th, pitch, {0.0f, 0.0f});
    }
    out = t;
    ++stats.tilesBuilt;
    return true;
  }

  // Builds the missing tiles of the visible bodies within the frame budget. Returns true if it built any.
  bool buildVisibleTiles(ui::TileAtlas& atlas) {
    const float sc = s();
    uint64_t texels = 0;
    bool built = false;
    bool more = false;
    for (const uint32_t v : visNodes) {
      const SymbolSpec& spec = scene->specs[scene->nodes[v].spec];
      BodyTile& t = tiles[spec.bodyKey];
      const bool current = t.scale == sc && atlas.valid(t.fill) && atlas.valid(t.stroke);
      if (current || (t.failed && t.scale == sc)) continue;
      if (texels > kTileBuildTexelsPerFrame) {
        more = true;
        break;
      }
      BodyTile fresh;
      if (buildTile(atlas, spec, sc, fresh)) {
        t = fresh;
        texels += static_cast<uint64_t>(fresh.fill.w) * fresh.fill.h * 2;
        built = true;
      } else {
        t.failed = true;
        t.scale = sc;
        ++stats.tileFailures;
      }
    }
    tilesWanted = more;
    return built;
  }
};

CircuitCanvas::CircuitCanvas(std::string name) : Widget(std::move(name)), impl_(std::make_unique<Impl>(*this)) {
  setFocusable(true);
  setClipChildren(true);
  setLayout(ui::LayoutKind::Custom);  // arrange(): a fit asked for before the first layout happens there
}

void CircuitCanvas::arrange(ui::LayoutPass& /*pass*/) {
  if (impl_->fitPending && !rect().empty()) impl_->fit();
}

CircuitCanvas::~CircuitCanvas() = default;

void CircuitCanvas::setScene(std::shared_ptr<const CircuitScene> scene, bool fit, bool keepTiles) {
  impl_->scene = std::move(scene);
  impl_->findBoxNames();  // IS.8b
  impl_->clearLift();  // TX.block-drag: the lifted nodes were the old scene's (the host lifts them again in the new one)
  impl_->selection = {};
  impl_->bandBase = {};  // (indices of the old scene: rebaseBand)
  impl_->hover = {};
  if (!keepTiles) impl_->tiles.clear();
  impl_->chunks.clear();
  impl_->chunkScale = 0.0f;
  impl_->wireLit.clear();
  impl_->markedWire = UINT32_MAX;
  impl_->resetSelectionFlags();
  impl_->buildFaces();  // TMM.4
  impl_->syncOrbits();  // TX.orbit-ports: before the cables (their ends on orbiting ports)
  impl_->syncCables();  // TX.cables: after the faces (a cable onto a control ends on its live anchor)
  impl_->linkOrbits();
  if (impl_->rescaled) impl_->zoomed();  // TX.resize: a rescaled face settles like a zoom (its tiles, a panel's layout)
  if (fit) {
    impl_->fitReadable = true;
    impl_->fit();
  }
  markDirty();
  impl_->pinsMoved();
}

const std::shared_ptr<const CircuitScene>& CircuitCanvas::scene() const noexcept { return impl_->scene; }
bool CircuitCanvas::painting() const noexcept { return impl_->painting != 0; }
const CircuitCanvas::View& CircuitCanvas::view() const noexcept { return impl_->view; }

void CircuitCanvas::setView(const View& v) {
  View n = v;
  n.zoom = std::clamp(n.zoom, impl_->zoomMin, impl_->zoomMax);
  if (n == impl_->view) return;
  const bool zoomChanged = n.zoom != impl_->view.zoom;
  impl_->view = n;
  impl_->fitPending = false;
  if (zoomChanged) impl_->zoomed();
  else markDirty();
  impl_->pinsMoved();
  if (onViewMoved) onViewMoved();
}

void CircuitCanvas::setZoomLimits(double min, double max) {
  impl_->zoomMin = std::max(min, 1e-300);
  impl_->zoomMax = std::max(max, impl_->zoomMin);
}
double CircuitCanvas::zoomFloor() const noexcept {
  const double own = impl_->zoomFloor(), host = onZoomFloor ? onZoomFloor() : 0.0;
  return host > 0.0 ? std::min(own, host) : own;
}
void CircuitCanvas::setFarLevel(bool on) {
  if (impl_->farOff == !on) return;
  impl_->farOff = !on;
  markDirty();
}
void CircuitCanvas::setLeastCable(float px) {
  if (impl_->leastCable == px) return;
  impl_->leastCable = px;
  markDirty();
}


void CircuitCanvas::fitToRead() {
  const double z = impl_->view.zoom;
  impl_->fitReadable = true;
  impl_->fit();
  if (impl_->view.zoom != z) impl_->zoomed();
  if (onViewMoved) onViewMoved();
}

void CircuitCanvas::fitAll() {
  const double z = impl_->view.zoom;
  impl_->fitReadable = false;
  impl_->fit();
  if (impl_->view.zoom != z) impl_->zoomed();
  if (onViewMoved) onViewMoved();
}

void CircuitCanvas::zoomAt(Vec2 device, double factor) {
  if (onMovedByHand) onMovedByHand();
  View v = impl_->view;
  // MX.18: a step stops at the floor (the whole scene with a margin) and the cap (the host's, about this point); a
  // zoom already past one is not pulled back by a step the other way.
  double z = v.zoom * factor;
  if (factor > 1.0) z = std::min(z, std::max(v.zoom, onZoomCap ? onZoomCap(device) : impl_->zoomMax));
  else z = std::max(z, std::min(v.zoom, zoomFloor()));
  if (z == v.zoom) return;
  const double sc = impl_->uiScale();
  const double lx = (device.x - rect().x) / sc, ly = (device.y - rect().y) / sc;  // logical px from the corner
  const double wx = v.x + lx / v.zoom, wy = v.y + ly / v.zoom;
  v.zoom = z;
  v.x = wx - lx / z;
  v.y = wy - ly / z;
  setView(v);
}

void CircuitCanvas::panBy(float dx, float dy) {
  if (onMovedByHand) onMovedByHand();
  View v = impl_->view;
  const double k = 1.0 / (v.zoom * impl_->uiScale());
  v.x -= dx * k;
  v.y -= dy * k;
  setView(v);
}

float CircuitCanvas::deviceScale() const noexcept { return impl_->s(); }
Vec2 CircuitCanvas::toDevice(Point2 w) const noexcept { return {impl_->devX(w.x), impl_->devY(w.y)}; }
Point2 CircuitCanvas::toWorld(Vec2 d) const noexcept {
  const double k = 1.0 / (impl_->view.zoom * impl_->uiScale());
  return {static_cast<float>(impl_->view.x + (d.x - rect().x) * k), static_cast<float>(impl_->view.y + (d.y - rect().y) * k)};
}
CircuitCanvas::Lod CircuitCanvas::lod() const noexcept { return impl_->lod(); }
const CircuitCanvas::Selection& CircuitCanvas::selection() const noexcept { return impl_->selection; }
const CircuitCanvas::Stats& CircuitCanvas::stats() const noexcept { return impl_->stats; }
CircuitCanvas::Stats& CircuitCanvas::counts() noexcept { return impl_->stats; }
bool CircuitCanvas::timed() const noexcept { return impl_->timed; }
void CircuitCanvas::setTimed(bool on) noexcept { impl_->timed = on; }
bool CircuitCanvas::zooming() const noexcept { return impl_->zooming; }
bool CircuitCanvas::tilesPending() const noexcept { return impl_->tilesWanted; }
void CircuitCanvas::dropTiles() {
  impl_->tiles.clear();
  impl_->faceTiles.clear();
  impl_->chunks.clear();
  impl_->chunkScale = 0.0f;
  markDirty();
}

bool CircuitCanvas::nodeSelected(uint32_t v) const noexcept { return v < impl_->nodeSel.size() && impl_->nodeSel[v]; }
bool CircuitCanvas::wireSelected(uint32_t w) const noexcept { return w < impl_->wireSel.size() && impl_->wireSel[w]; }

void CircuitCanvas::select(std::span<const uint32_t> nodes, std::span<const uint32_t> wires, bool add) {
  Selection s = add ? impl_->selection : Selection{};
  s.nodes.insert(s.nodes.end(), nodes.begin(), nodes.end());
  s.wires.insert(s.wires.end(), wires.begin(), wires.end());
  for (auto* v : {&s.nodes, &s.wires}) {
    std::sort(v->begin(), v->end());
    v->erase(std::unique(v->begin(), v->end()), v->end());
  }
  if (s.nodes == impl_->selection.nodes && s.wires == impl_->selection.wires) return;
  impl_->selection = std::move(s);
  impl_->selectionChanged();
}

void CircuitCanvas::clearSelection() {
  if (impl_->selection.nodes.empty() && impl_->selection.wires.empty()) return;
  impl_->selection = {};
  impl_->selectionChanged();
}

void CircuitCanvas::setPinStubsNearOnly(bool on) {
  if (impl_->stubsNearOnly == on) return;
  impl_->stubsNearOnly = on;
  markDirty();
}
void CircuitCanvas::setFitAlignLeft(bool on) noexcept { impl_->fitLeft = on; }

void CircuitCanvas::setTerminalPillMinZoom(double zoom) {
  if (impl_->pillMinZoom == zoom) return;
  impl_->pillMinZoom = zoom;
  markDirty();
}

void CircuitCanvas::markWire(uint32_t wire) {
  if (impl_->markedWire == wire) return;
  impl_->markedWire = wire;
  markDirty();
}
uint32_t CircuitCanvas::markedWire() const noexcept { return impl_->markedWire; }

void CircuitCanvas::setWireLit(uint32_t wire, bool lit) {
  if (wire >= impl_->wireLit.size() || (impl_->wireLit[wire] != 0) == lit) return;
  impl_->wireLit[wire] = lit ? 1 : 0;
  markDirty();
}

namespace {
// SM.9: a round (circle or oval) block is its outline, not its rect: a press in the rect's corners misses it (a unit of
// slack for the rim).
bool inRoundBody(const SceneNode& n, Point2 w) noexcept {
  return !n.outline.round || !n.outline.valid() || outlineDistance(n.outline, w) <= 1.0f;
}
}  // namespace

bool CircuitCanvas::Impl::cableCovered(uint32_t i, Point2 w, bool ownA, bool ownB) const {
  const CableRef& c = cables[i];
  const CircuitScene& sc = *scene;
  if (sc.grid.cols == 0 || sc.grid.rows == 0) return false;
  uint32_t c0, r0, c1, r1;
  sc.grid.cellRange(w.x, w.y, w.x, w.y, c0, r0, c1, r1);
  const uint32_t cell = r0 * sc.grid.cols + c0;
  for (uint32_t k = sc.grid.nodeBegin[cell]; k < sc.grid.nodeBegin[cell + 1]; ++k) {
    const uint32_t v = sc.grid.nodeItems[k];
    const SceneNode& n = sc.nodes[v];
    if (n.hidden || n.level < c.level || lifted(v) || (ownA && v == c.fromNode) || (ownB && v == c.toNode)) continue;
    if (n.w <= 0.0f || n.h <= 0.0f || bare(v)) continue;
    if (w.x >= n.x && w.x <= n.x + n.w && w.y >= n.y && w.y <= n.y + n.h && inRoundBody(n, w)) return true;
  }
  return false;
}

CanvasHit CircuitCanvas::hitTest(Vec2 d) const noexcept {
  const Impl& m = *impl_;
  if (!m.scene || !rect().contains(d)) return {};
  const CircuitScene& sc = *m.scene;
  const float s = m.s();
  const Point2 w = toWorld(d);
  const float pinR = 5.0f * m.uiScale() / s, wireR = 4.0f * m.uiScale() / s;
  uint32_t c0, r0, c1, r1;
  sc.grid.cellRange(w.x - pinR, w.y - pinR, w.x + pinR, w.y + pinR, c0, r0, c1, r1);
  CanvasHit best;
  float bestPin = pinR;
  // TX.block-drag: lifted blocks first (drawn over the rest), where they are drawn: the point moved back by their offset.
  // TX.drag-grow: then the shifted nodes, each where its layer has it.
  for (const std::span<const uint32_t> set : {std::span<const uint32_t>(m.dragNodes), std::span<const uint32_t>(m.shiftNodes)}) {
    for (const uint32_t v : set) {
      const SceneNode& n = sc.nodes[v];
      if (n.hidden || m.inert(v)) continue;
      const Point2 l{w.x - m.shiftOf(v).x, w.y - m.shiftOf(v).y};
      for (uint32_t p = 0; p < n.pinCount; ++p) {
        const ScenePin& pin = sc.pins[n.firstPin + p];
        if (!pin.visible) continue;
        const Point2 at = m.pinXY(n.firstPin + p);  // TX.orbit-ports: an orbiting port where it is now
        const float dd = std::max(std::fabs(at.x - l.x), std::fabs(at.y - l.y));
        if (dd <= bestPin) {
          bestPin = dd;
          best = {CanvasHit::Kind::Pin, n.firstPin + p};
        }
      }
    }
    if (best.kind != CanvasHit::Kind::None) return best;
  }
  // TX.orbit-ports: an orbiting port sits outside its block (up to a port's width at the block's largest scale): the
  // nodes of the cells that far around.
  if (!m.orbits.empty()) {
    const float reach = pinR + 2.0f * (kOrbitPortR + kOrbitGap) * 3.0f;
    sc.grid.cellRange(w.x - reach, w.y - reach, w.x + reach, w.y + reach, c0, r0, c1, r1);
  }
  for (uint32_t r = r0; r <= r1; ++r)
    for (uint32_t c = c0; c <= c1; ++c) {
      const uint32_t cell = r * sc.grid.cols + c;
      for (uint32_t k = sc.grid.nodeBegin[cell]; k < sc.grid.nodeBegin[cell + 1]; ++k) {
        if (m.lifted(sc.grid.nodeItems[k]) || m.inert(sc.grid.nodeItems[k])) continue;  // (MX.11: too small)
        const SceneNode& n = sc.nodes[sc.grid.nodeItems[k]];
        for (uint32_t p = 0; p < n.pinCount; ++p) {
          const ScenePin& pin = sc.pins[n.firstPin + p];
          if (!pin.visible) continue;
          const Point2 at = m.pinXY(n.firstPin + p);  // TX.orbit-ports
          const float dd = std::max(std::fabs(at.x - w.x), std::fabs(at.y - w.y));
          if (dd <= bestPin) {
            bestPin = dd;
            best = {CanvasHit::Kind::Pin, n.firstPin + p};
          }
        }
      }
    }
  if (best.kind != CanvasHit::Kind::None) return best;
  // TX.cables: drawn over the blocks, so before them: the simulated rope within 4 px (or the tube's half width); over a
  // face's control only a cable's plug (a press there goes to the control); BR21.D: over a face's param control (what a
  // cable drives) not even the plug — the control is hit.
  if (!m.cables.empty() && !m.onFaceParam(d)) {
    const bool control = m.onFaceControl(d);
    float dist = 0.0f;
    if (const uint32_t cw = m.cableAt(w, control ? m.plugReach() : m.cableReach(), control, dist); cw != UINT32_MAX)
      return {CanvasHit::Kind::Wire, cw};
  }
  // TX.block-drag: then the lifted blocks' bodies (a cable under one still hits: a splice finds the cable it is over).
  for (const std::span<const uint32_t> set : {std::span<const uint32_t>(m.dragNodes), std::span<const uint32_t>(m.shiftNodes)})
    for (size_t i = set.size(); i-- > 0;) {
      const SceneNode& n = sc.nodes[set[i]];
      const float lx = w.x - m.shiftOf(set[i]).x, ly = w.y - m.shiftOf(set[i]).y;
      if (!n.hidden && !m.inert(set[i]) && lx >= n.x && lx <= n.x + n.w && ly >= n.y && ly <= n.y + n.h && inRoundBody(n, {lx, ly})) return {CanvasHit::Kind::Node, set[i]};
    }
  sc.grid.cellRange(w.x, w.y, w.x, w.y, c0, r0, c1, r1);
  const uint32_t cell = r0 * sc.grid.cols + c0;
  for (uint32_t k = sc.grid.nodeBegin[cell + 1]; k-- > sc.grid.nodeBegin[cell];) {
    const uint32_t i = sc.grid.nodeItems[k];
    if (m.lifted(i) || m.inert(i)) continue;
    const SceneNode& n = sc.nodes[i];
    if (!n.hidden && w.x >= n.x && w.x <= n.x + n.w && w.y >= n.y && w.y <= n.y + n.h && (inRoundBody(n, w) || m.facePart(i, w)))
      return {CanvasHit::Kind::Node, i};
  }
  sc.grid.cellRange(w.x - wireR, w.y - wireR, w.x + wireR, w.y + wireR, c0, r0, c1, r1);
  float bestWire = wireR;
  for (uint32_t r = r0; r <= r1; ++r)
    for (uint32_t c = c0; c <= c1; ++c) {
      const uint32_t cl = r * sc.grid.cols + c;
      for (uint32_t k = sc.grid.segBegin[cl]; k < sc.grid.segBegin[cl + 1]; ++k) {
        const SceneSegment& sg = sc.segments[sc.grid.segItems[k]];
        if (sc.wires[sg.wire].cable) continue;  // TX.cables: hit above, by the rope as it hangs now
        if (!m.liftWire.empty() && m.liftWire[sg.wire] != 0 && !m.dragCopies) continue;  // TX.block-drag: re-routed by the drop
        const Point2 a = sc.points[sg.point], b = sc.points[sg.point + 1];
        const float dx = std::max({std::min(a.x, b.x) - w.x, 0.0f, w.x - std::max(a.x, b.x)});
        const float dy = std::max({std::min(a.y, b.y) - w.y, 0.0f, w.y - std::max(a.y, b.y)});
        const float dd = std::max(dx, dy);
        if (dd <= bestWire) {
          bestWire = dd;
          best = {CanvasHit::Kind::Wire, sg.wire};
        }
      }
    }
  return best;
}

// ---- paint ----------------------------------------------------------------------------------------------------------

namespace {

// Crisp orthogonal line from a to b (device px), extended by half its thickness at both ends so corners close.
void crispSegment(ui::DrawList& dl, Vec2 a, Vec2 b, Rgba col, float t) {
  const float h = t * 0.5f;
  if (a.y == b.y) dl.addHLine(std::min(a.x, b.x) - h, std::max(a.x, b.x) + h, a.y, col, t);
  else dl.addVLine(a.x, std::min(a.y, b.y) - h, std::max(a.y, b.y) + h, col, t);
}

// BR.wires: a flow arrowhead centred on `at`, pointing along `dir` (unit), `hw` px to each side of the wire.
// CB.2 (user 2026-12-09: "make the orthogonal cables a bit thinner"): an orthogonal cable's tube against a rope's
// (its glow, shadow, halo and grooves are all in units of its width; the hit width stays the rope's: cableReach).
constexpr float kOrthoTube = 0.7f;

void flowArrow(ui::DrawList& dl, Vec2 at, Vec2 dir, float hw, Rgba col) {
  const float l = 1.7f * hw;
  const Vec2 tip{at.x + dir.x * 0.5f * l, at.y + dir.y * 0.5f * l}, base{at.x - dir.x * 0.5f * l, at.y - dir.y * 0.5f * l};
  dl.addTriangleFilled(tip, {base.x - dir.y * hw, base.y + dir.x * hw}, {base.x + dir.y * hw, base.y - dir.x * hw}, col);
}

// Dashed crisp orthogonal line; `phase` (device px into the pattern) continues across segments.
void dashedSegment(ui::DrawList& dl, Vec2 a, Vec2 b, Rgba col, float t, float on, float off, float& phase) {
  const bool horiz = a.y == b.y;
  const float len = horiz ? std::fabs(b.x - a.x) : std::fabs(b.y - a.y);
  const float dir = horiz ? (b.x >= a.x ? 1.0f : -1.0f) : (b.y >= a.y ? 1.0f : -1.0f);
  const float period = on + off;
  float pos = 0.0f;
  while (pos < len) {
    const float inPeriod = std::fmod(phase, period);
    const bool drawing = inPeriod < on;
    const float run = std::min(len - pos, drawing ? on - inPeriod : period - inPeriod);
    if (drawing && run > 0.0f) {
      const float p0 = pos, p1 = pos + run;
      if (horiz) dl.addHLine(a.x + dir * p0, a.x + dir * p1, a.y, col, t);
      else dl.addVLine(a.x, a.y + dir * p0, a.y + dir * p1, col, t);
    }
    pos += run;
    phase += run;
  }
}

// Offsets an orthogonal polyline by d to its left (mitred corners).
void offsetPolyline(const std::vector<Vec2>& in, float d, std::vector<Vec2>& out) {
  out.resize(in.size());
  auto normal = [](Vec2 a, Vec2 b) {
    const float dx = b.x - a.x, dy = b.y - a.y;
    const float l = std::max(std::fabs(dx), std::fabs(dy));
    return l > 0 ? Vec2{dy / l, -dx / l} : Vec2{0, 0};
  };
  for (size_t i = 0; i < in.size(); ++i) {
    const Vec2 np = i > 0 ? normal(in[i - 1], in[i]) : normal(in[0], in[1]);
    const Vec2 nn = i + 1 < in.size() ? normal(in[i], in[i + 1]) : np;
    Vec2 o = (np.x == nn.x && np.y == nn.y) ? np : Vec2{np.x + nn.x, np.y + nn.y};
    out[i] = {in[i].x + d * o.x, in[i].y + d * o.y};
  }
}

}  // namespace

// ---- TX.cables: drawing ---------------------------------------------------------------------------------------------

void CircuitCanvas::Impl::paintCables(ui::PaintContext& ctx, Point2 w0, Point2 w1, int8_t which, CableStage stage, uint8_t level) {
  const Stage clocked(self, &Stats::cablesMs);
  Stats& st = stats;
  const bool underStage = stage == CableStage::Under;
  // Far: the cables are in the cached chunks; only the loose cable (TX.node-menu-fix1) is drawn here (TX.block-drag: and
  // the lifted blocks' cables, thin, as they hang now).
  const bool farLod = lod() == Lod::Far;
  const bool withLoose = anyLoose() && which != 0 && !underStage;
  auto picked = [&](const CableRef& c) {
    return which < 0 || liftWire.empty() ? which <= 0 : (liftWire[c.wire] != 0) == (which == 1) || (dragCopies && which == 0);
  };
  if (farLod && which == 1 && !cables.empty() && !underStage) {
    for (uint32_t i = 0; i < cables.size(); ++i) {
      if (!picked(cables[i])) continue;
      farPts.clear();
      for (const Point2 q : sim.points(i)) farPts.push_back({devX(q.x), devY(q.y)});
      ui::smoothPolyline(ctx.dl, farPts, farWireCol, std::max(0.35f, farThin - 0.6f));
    }
  }
  if ((cables.empty() || farLod) && !withLoose) return;
  const ui::Theme& th = *ctx.res.theme;
  const auto& C = th.circuit;
  const CircuitScene& sc = *scene;
  ui::DrawList& dl = ctx.dl;
  const float us = ctx.scale.factor;
  const float w = cableWidth();
  // A control's anchor moves with its face (a slider's handle, a panel laid out again after a zoom): the cable's end
  // follows it at once, onto its rest shape (a layout is no push: nothing swings). Its damage reaches the next frame
  // (this one is clipped to its own). All are looked at once a frame; in its later passes only those on the faces that the pass before
  // painted: nothing else moves a control between two of them.
  if (!farLod && which != 1 && !underStage) {
    const bool all = ctx.frame == 0 || anchorsFrame != ctx.frame;
    anchorsFrame = ctx.frame;
    followControls(all ? nullptr : &anchorsClip);
    anchorsClip = ctx.clip;
  }
  // Cables over the face whose control the pointer is on fade (the control reads; a press there goes to it).
  bool fadeOn = false;
  ui::Rect fade{};
  if (faceHover >= 0 && static_cast<size_t>(faceHover) < faces.size() && faces[static_cast<size_t>(faceHover)].face->hoveredPart() >= 0) {
    const SceneNode& n = sc.nodes[faces[static_cast<size_t>(faceHover)].node];
    fade = {n.x, n.y, n.x + n.w, n.y + n.h};
    fadeOn = true;
  }
  const float pad = (4.5f * w + 6.0f) / s(), fadeOut = cableFade();  // IS.4
  cdraw.clear();
  cpts.clear();
  carc.clear();
  Vec2 dev[kCableMaxPoints];
  // A rope's device polyline: Catmull-Rom through its points, ≈ 12 px chords (≤ 3 per segment; the rope bends gently):
  // smooth at every zoom, few vertices.
  auto spline = [&](std::span<const Point2> P) {
    const uint32_t n = static_cast<uint32_t>(P.size());
    for (uint32_t k = 0; k < n; ++k) dev[k] = {devX(P[k].x), devY(P[k].y)};
    cableSpline(dev, n, cpts);
  };
  // CB.1: an orthogonal cable's device polyline: its corners rounded (kOrthoCorner at its scale; chords of ≈ 3 px), with
  // exact normals (a corner too tight to round: a mitre).
  auto rounded = [&](std::span<const Point2> P, float scale, float hw) {
    const uint32_t n = std::min<uint32_t>(static_cast<uint32_t>(P.size()), kOrthoMaxPoints);
    for (uint32_t k = 0; k < n; ++k) dev[k] = {devX(P[k].x), devY(P[k].y)};
    cnrm.resize(cpts.size());
    const float r = std::max(kOrthoCorner * scale * s(), 1.1f * hw);
    const uint32_t steps = std::clamp(static_cast<uint32_t>(std::ceil(r * 0.5f)), 2u, 6u);
    orthoRounded(dev, n, r, steps, std::min(1.5f, 0.5f * hw), cpts, &cnrm);
  };
  auto colourOf = [&](const WireStyle& ws, bool lit) {
    if (ws.error) return th.code.error;  // WI.2: cut from the compile
    if (ws.boolean) return lit ? C.wireBoolLit : C.wireBool;
    if (ws.rate == WireRate::Const) return C.wireConst;
    if (ws.notes) return C.wireNotes;
    if (ws.modulation) return C.wireMod;
    return ws.rate == WireRate::Param ? C.wireParam : C.wireAudio;
  };
  // TX.block-drag: the tube by the smaller of its ends' scales (≤ 1), each plug by its own block's (a tiny block's
  // plugs are tiny, a large one's up to twice the zoom's).
  auto tubeOf = [&](float k) { return std::max(std::min(1.0f, us), w * std::clamp(k, 0.1f, 1.0f)); };
  auto plugOf = [&](float k) { return std::max(std::min(1.0f, us), w * std::clamp(k, 0.1f, 2.0f)); };
  const uint32_t pointed = hover.kind == CanvasHit::Kind::Node ? hover.index
                           : hover.kind == CanvasHit::Kind::Pin && hover.index < sc.pins.size() ? sc.pins[hover.index].node : UINT32_MAX;
  const auto asked = [&](uint32_t v) { return v == pointed || (v < nodeSel.size() && nodeSel[v] != 0); };
  for (uint32_t i = 0; !farLod && i < cables.size(); ++i) {
    const CableSim::Box& bx = sim.bounds(i);
    if (bx.x1 < w0.x - pad || bx.x0 > w1.x + pad || bx.y1 < w0.y - pad || bx.y0 > w1.y + pad) continue;
    if (fadeOut < 1.0f && std::max(bx.x1 - bx.x0, bx.y1 - bx.y0) * s() < 2.0f) continue;  // IS.4: nothing to see
    const CableRef& c = cables[i];
    if (!picked(c) || bare(c.fromNode) || bare(c.toNode)) continue;  // MX.11: inside an area drawn as bare boxes: none (BR.Y: sketches keep theirs)
    // CB.2: a signal cable lies under its level's blocks (Under), its plugs over them (Over).
    const bool under = stage != CableStage::All && cableUnder(i);
    if (underStage && (!under || c.level != level)) continue;
    const SceneWire& sw = sc.wires[c.wire];
    const std::span<const Point2> P = sim.points(i);
    CableDraw d;
    d.cable = i;
    d.first = static_cast<uint32_t>(cpts.size());
    d.ortho = c.ortho;
    d.noPlugs = underStage;
    d.plugsOnly = under && !underStage;
    const float ka = nodeScale(c.fromNode), kb = nodeScale(c.toNode);
    d.w = d.ref = tubeOf(std::min(ka, kb));
    if (c.ortho) d.w = std::max(std::min(1.0f, us), kOrthoTube * d.w);
    if (sw.style.lanes != 0) d.w *= kLaneCableWidth, d.ref *= kLaneCableWidth;  // FD.2: a ribbon (its plugs stay a cable's)
    if (c.ortho) d.corner = std::max(kOrthoCorner * sim.orthoEnds(i).scale * s(), 1.1f * 0.5f * d.w);
    if (d.plugsOnly) {
      for (const Point2 q : P) cpts.push_back({devX(q.x), devY(q.y)});
      d.showA = !cableCovered(i, P.front(), true, false);
      d.showB = !cableCovered(i, P.back(), false, true);
    } else if (c.ortho) {
      rounded(P, sim.orthoEnds(i).scale, 0.5f * d.w);
    } else {
      spline(P);
    }
    d.count = static_cast<uint32_t>(cpts.size()) - d.first;
    const WireStyle& ws = sw.style;
    d.sel = (c.wire < wireSel.size() && wireSel[c.wire] != 0) || c.wire == markedWire;
    d.hov = hover.kind == CanvasHit::Kind::Wire && hover.index == c.wire;
    d.marked = c.wire == markedWire;
    d.col = d.marked ? C.selected : colourOf(ws, c.wire < wireLit.size() && wireLit[c.wire]);
    d.glow = c.glowShown;
    d.poly = ws.poly;
    d.lanes = ws.lanes;
    d.lanesStereo = ws.lanesStereo;
    d.alpha = (sw.inactive && !d.sel && !d.hov ? kInactiveAlpha : 1.0f) * fadeOut;
    if (sw.quiet && !d.sel && !d.hov && !asked(c.fromNode) && !asked(c.toNode)) {  // IS.5
      d.col = ui::lerp(d.col, th.text.secondary, kQuietGrey);
      d.w *= kQuietWidth, d.ref *= kQuietWidth;
      d.alpha *= kQuietAlpha;
    }
    if (fadeOn && bx.x1 >= fade.x0 && bx.x0 <= fade.x1 && bx.y1 >= fade.y0 && bx.y0 <= fade.y1)
      for (const Point2 q : P)
        if (q.x >= fade.x0 && q.x <= fade.x1 && q.y >= fade.y0 && q.y <= fade.y1) {
          d.alpha *= kCableFade;
          break;
        }
    d.flip = P.back().x < P.front().x ? -1.0f : 1.0f;
    d.plugA = plugOf(ka);
    d.plugB = plugOf(kb);
    cdraw.push_back(d);
  }
  // TX.node-menu-fix1: the cable being drawn out, last (over the others), highlighted when it snaps to a target.
  for (const Loose& l : loose) {
    if (!withLoose || !l.on || l.sim.size() == 0) continue;
    const std::span<const Point2> P = l.sim.points(0);
    CableDraw d;
    d.cable = UINT32_MAX;
    d.first = static_cast<uint32_t>(cpts.size());
    spline(P);
    d.count = static_cast<uint32_t>(cpts.size()) - d.first;
    d.col = colourOf(l.style, false);
    d.poly = l.style.poly;
    d.lanes = l.style.lanes;
    d.lanesStereo = l.style.lanesStereo;
    d.sel = l.snap;
    d.flip = P.back().x < P.front().x ? -1.0f : 1.0f;
    d.w = d.ref = d.plugA = d.plugB = w;
    cdraw.push_back(d);
  }
  if (cdraw.empty()) return;
  // Normals (the highlight on each cable's upper side) and arc lengths (the flow of light).
  cnrm.resize(cpts.size());
  carc.resize(cpts.size());
  for (const CableDraw& d : cdraw) {
    const Vec2* p = cpts.data() + d.first;
    float arc = 0.0f;
    for (uint32_t k = 0; k < d.count; ++k) {
      const Vec2 a = p[k > 0 ? k - 1 : 0], b = p[k + 1 < d.count ? k + 1 : d.count - 1];
      const float tx = b.x - a.x, ty = b.y - a.y, l = std::sqrt(tx * tx + ty * ty);
      if (!d.ortho || d.plugsOnly) cnrm[d.first + k] = l > 1e-6f ? Vec2{ty / l * d.flip, -tx / l * d.flip} : Vec2{0.0f, -1.0f};
      if (k > 0) arc += std::hypot(p[k].x - p[k - 1].x, p[k].y - p[k - 1].y);
      carc[d.first + k] = arc;
    }
  }
  const bool far = w < 3.0f;  // thin (mid zoom): no shadow, no glow layers beyond the core
  float off[kStyledLanesMax];
  Rgba cols[kStyledLanesMax];
  // TH.2: the theme's cable style, once for the pass: a styled cross-section (null: plain), and Glow's standing halo.
  const CableProfile styled = styledProfile(th.style.cable);
  const float styledWidth = styled != nullptr ? 1.3f : 1.0f;  // stripes and traces need a little more width to read
  const float standingGlow = th.style.cable == ui::Theme::CableStyle::Glow ? 0.5f : 0.0f;
  // 1. Soft drop shadows on what the cables cross, below and right of them.
  if (!far) {
    for (const CableDraw& d : cdraw) {
      if (d.ref < 3.0f || d.plugsOnly) continue;
      const float hw = 0.5f * d.w;
      const Vec2 shift{0.25f * d.w, 0.7f * d.w + us};
      const Rgba sh = ui::rgba(0, 0, 0, static_cast<uint32_t>(std::lround(100.0f * d.alpha)));
      const float o[3] = {1.7f * hw + us, 0.0f, -1.7f * hw - us};
      const Rgba c3[3] = {ui::withAlpha(sh, 0), sh, ui::withAlpha(sh, 0)};
      cableRibbon(dl, cpts.data() + d.first, cnrm.data() + d.first, d.count, o, c3, 3, nullptr, shift);
    }
  }
  // 2. The glow around lit cables (additive light, under the tubes so they stay solid).
  const double now = self.tree() != nullptr ? self.tree()->now() : 0.0;
  bool anyGlow = false;
  for (const CableDraw& d : cdraw) anyGlow = anyGlow || ((d.glow > 0.0f || standingGlow > 0.0f) && !d.plugsOnly);
  if (anyGlow) {
    dl.setBlend(ui::BlendMode::Additive);
    for (const CableDraw& d : cdraw) {
      const float g = std::max(d.glow, standingGlow * fadeOut) * d.alpha, halo = 2.0f * us * fadeOut;
      if (g <= 0.0f || d.plugsOnly) continue;
      const float hw = 0.5f * d.w;
      const float o[5] = {4.5f * hw + halo, 1.6f * hw, 0.0f, -1.6f * hw, -4.5f * hw - halo};
      const Rgba c5[5] = {ui::withAlpha(d.col, 0), ui::setAlpha(d.col, 0.3f * g), ui::setAlpha(d.col, 0.65f * g),
                          ui::setAlpha(d.col, 0.3f * g), ui::withAlpha(d.col, 0)};
      cableRibbon(dl, cpts.data() + d.first, cnrm.data() + d.first, d.count, o, c5, 5);
      ++st.cablesGlowing;
    }
    dl.setBlend(ui::BlendMode::Alpha);
  }
  // 3. The tubes (selected and hovered ones last, with a halo), their twin core when per voice, the plugs.
  for (int emph = 0; emph < 2; ++emph)
    for (const CableDraw& d : cdraw) {
      if ((d.sel || d.hov || d.cable == UINT32_MAX) != (emph == 1)) continue;  // the loose cable on top
      const Vec2* p = cpts.data() + d.first;
      const Vec2* nr = cnrm.data() + d.first;
      const float hw = 0.5f * d.w, feather = std::min(1.0f, 0.35f * hw);
      const float chord = std::hypot(p[d.count - 1].x - p[0].x, p[d.count - 1].y - p[0].y);
      const float plugK = std::clamp(chord / (3.5f * (d.plugA + d.plugB)), 0.3f, 1.0f);
      const float reach = 2.4f * d.plugA * plugK, reachB = 2.4f * d.plugB * plugK;
      if (d.plugsOnly) {
        // CB.2: an under-cable after the blocks — the stretch that runs over its own end block to a jack on its face
        // (none for a port on the block's edge), then its plugs, each along its end segment.
        const CableRef& c = cables[d.cable];
        const uint32_t lanes = styled != nullptr ? styled(d.col, hw * styledWidth, feather, d.alpha, off, cols)
                                                 : (leadProfile(d.col, hw, feather, d.alpha, off, cols), kTubeLanes);
        for (int end = 0; end < 2; ++end) {
          const uint32_t v = end == 0 ? c.fromNode : c.toNode;
          if (v >= sc.nodes.size() || !(end == 0 ? d.showA : d.showB)) continue;
          const SceneNode& n = sc.nodes[v];
          if (n.hidden || n.w <= 0.0f || n.h <= 0.0f) continue;
          const float x0 = devX(n.x), y0 = devY(n.y), x1 = devX(n.x + n.w), y1 = devY(n.y + n.h);
          auto in = [&](Vec2 q) { return q.x > x0 + 1.0f && q.x < x1 - 1.0f && q.y > y0 + 1.0f && q.y < y1 - 1.0f; };
          auto at = [&](uint32_t k) { return end == 0 ? p[k] : p[d.count - 1 - k]; };
          if (!in(at(0))) continue;
          Vec2 q[kOrthoMaxPoints + 1], qn[kOrthoMaxPoints + 1];
          uint32_t m = 0;
          q[m++] = at(0);
          for (uint32_t k = 1; k < d.count && m <= kOrthoMaxPoints; ++k) {
            const Vec2 b = at(k);
            if (in(b)) {
              q[m++] = b;
              continue;
            }
            // Out through the block's edge: cut there (the segment is axis-aligned).
            q[m++] = {std::clamp(b.x, x0, x1), std::clamp(b.y, y0, y1)};
            break;
          }
          if (m < 2) continue;
          for (uint32_t k = 0; k < m; ++k) {  // mitred normals of an axis-aligned polyline
            Vec2 nn{0.0f, 0.0f};
            for (const uint32_t e : {k > 0 ? k - 1 : 0u, k + 1 < m ? k : m - 2}) {
              const float dx = q[e + 1].x - q[e].x, dy = q[e + 1].y - q[e].y, l = std::sqrt(dx * dx + dy * dy);
              if (l > 1e-4f) nn = {nn.x + dy / l, nn.y - dx / l};
            }
            if (k > 0 && k + 1 < m && std::fabs(nn.x) > 0.5f && std::fabs(nn.y) > 0.5f) qn[k] = nn;  // a corner: both
            else if (const float l = std::sqrt(nn.x * nn.x + nn.y * nn.y); l > 1e-4f) qn[k] = {nn.x / l, nn.y / l};
            else qn[k] = {0.0f, -1.0f};
          }
          cableRibbon(dl, q, qn, m, off, cols, lanes);
        }
        auto segDir = [&](bool atB) {
          for (uint32_t k = 1; k < d.count; ++k) {
            const Vec2 a = atB ? p[d.count - 1] : p[0], b = atB ? p[d.count - 1 - k] : p[k];
            const float dx = b.x - a.x, dy = b.y - a.y, l = std::sqrt(dx * dx + dy * dy);
            if (l > 1e-3f) return Vec2{dx / l, dy / l};
          }
          return atB ? Vec2{-1.0f, 0.0f} : Vec2{1.0f, 0.0f};
        };
        if (d.showA) cablePlug(dl, p[0], segDir(false), d.plugA, d.col, d.alpha, plugK);
        if (d.showB) cablePlug(dl, p[d.count - 1], segDir(true), d.plugB, d.col, d.alpha, plugK);
        continue;
      }
      if (d.marked) {  // CD.1
        const Rgba h = ui::withAlpha(C.selected, 90);
        const float o[4] = {hw + 7.0f * us, hw + 4.0f * us, -hw - 4.0f * us, -hw - 7.0f * us};
        const Rgba c4[4] = {ui::withAlpha(h, 0), h, h, ui::withAlpha(h, 0)};
        cableRibbon(dl, p, nr, d.count, o, c4, 4);
      } else if (d.sel || d.hov) {
        const Rgba h = d.sel ? ui::withAlpha(C.selected, 230) : ui::withAlpha(C.hover, 190);
        const float o[4] = {hw + 2.6f * us, hw + 1.2f * us, -hw - 1.2f * us, -hw - 2.6f * us};
        const Rgba c4[4] = {ui::withAlpha(h, 0), h, h, ui::withAlpha(h, 0)};
        cableRibbon(dl, p, nr, d.count, o, c4, 4);
      }
      // CB.1: the free segment under the pointer (what a drag there moves), lit over the hover halo.
      if (d.ortho && d.hov && hoverSeg.wire == cables[d.cable].wire && hoverSeg.slot != kOrthoNone && !routeDrag.on) {
        const std::span<const Point2> P = sim.points(d.cable);
        if (static_cast<size_t>(hoverSeg.seg) + 1 < P.size()) {
          const Vec2 a{devX(P[hoverSeg.seg].x), devY(P[hoverSeg.seg].y)}, b{devX(P[hoverSeg.seg + 1].x), devY(P[hoverSeg.seg + 1].y)};
          const float dx = b.x - a.x, dy = b.y - a.y, l = std::sqrt(dx * dx + dy * dy);
          if (l > 1e-3f) {
            const Vec2 q[2] = {a, b}, nn[2] = {{dy / l, -dx / l}, {dy / l, -dx / l}};
            const Rgba h = ui::withAlpha(C.selected, 255);
            const float o[4] = {hw + 3.6f * us, hw + 2.0f * us, -hw - 2.0f * us, -hw - 3.6f * us};
            const Rgba c4[4] = {ui::withAlpha(h, 0), h, h, ui::withAlpha(h, 0)};
            cableRibbon(dl, q, nn, 2, o, c4, 4);
          }
        }
      }
      uint32_t lanes = kTubeLanes;
      if (styled != nullptr) lanes = styled(d.col, hw * styledWidth, feather, d.alpha, off, cols);
      else if (d.ortho) leadProfile(d.col, hw, feather, d.alpha, off, cols);
      else tubeProfile(d.col, hw, feather, d.alpha, off, cols);
      cableRibbon(dl, p, nr, d.count, off, cols, lanes);
      if (d.poly && d.ref >= 3.0f) {  // per voice: a twin-lead (a dark groove along the middle)
        const Rgba gr = ui::mulAlpha(ui::scaleRgb(d.col, 0.3f), d.alpha);
        const float o[3] = {0.3f * hw, 0.0f, -0.3f * hw};
        const Rgba c3[3] = {ui::withAlpha(gr, 0), gr, ui::withAlpha(gr, 0)};
        cableRibbon(dl, p, nr, d.count, o, c3, 3);
      }
      if (d.lanes != 0 && d.w >= 4.0f) {  // FD.2: a lane cable: a flat ribbon (three grooves between its strands)
        const Rgba gr = ui::mulAlpha(ui::scaleRgb(d.col, 0.35f), d.alpha);
        for (const float at : {-0.5f, 0.0f, 0.5f}) {
          const float o[3] = {(at + 0.13f) * hw, at * hw, (at - 0.13f) * hw};
          const Rgba c3[3] = {ui::withAlpha(gr, 0), gr, ui::withAlpha(gr, 0)};
          cableRibbon(dl, p, nr, d.count, o, c3, 3);
        }
      }
      // An orthogonal cable's path corners (device px): where its arrows and its badge may sit (CB.2).
      Point2 corners[kOrthoMaxPoints];
      uint32_t cornerCount = 0;
      if (d.ortho && d.cable != UINT32_MAX)
        for (const Point2 q : sim.points(d.cable))
          if (cornerCount < kOrthoMaxPoints) corners[cornerCount++] = {devX(q.x), devY(q.y)};
      // FD.2: a lane cable's lane count on a badge, a third of the way along (clear of the arrows), when the cable is
      // long enough to carry it. CB.2: on an orthogonal cable off the corners, as an arrow is (orthoStraightAt).
      bool badge = false;
      Vec2 badgeAt{};
      float bw = 0.0f, bh = 0.0f, badgePx = 0.0f;
      ui::TextRun badgeRun;
      if (d.lanes != 0 && d.ref >= 4.0f && d.count >= 2 && ctx.res.text != nullptr && ctx.res.uiFonts != nullptr) {
        const float* arc = carc.data() + d.first;
        ui::TextSystem& ts = *ctx.res.text;
        const ui::FontId font = ctx.res.uiFonts->small;
        badgePx = static_cast<float>(ts.metrics(font).pixelSize);
        char buf[12];  // SL.2: stereo lanes: "4 st"
        std::snprintf(buf, sizeof buf, d.lanesStereo ? "%u st" : "%u", static_cast<unsigned>(d.lanes));
        badgeRun = ts.shape(font, buf);
        bw = static_cast<float>(badgeRun.advance) + 8.0f * us, bh = badgePx + 3.0f * us;
        if (arc[d.count - 1] >= 5.0f * bw) {
          badge = true;
          OrthoMark mk;
          if (cornerCount >= 2 && orthoStraightAt(corners, cornerCount, 1.0f / 3.0f, d.corner, 0.5f * bw + 2.0f * us, std::max(reach, reachB), mk)) {
            badgeAt = {std::round(mk.at.x), std::round(mk.at.y)};
          } else {
            const float at = arc[d.count - 1] / 3.0f;
            uint32_t k = 1;
            while (k + 1 < d.count && arc[k] < at) ++k;
            const float seg = arc[k] - arc[k - 1], f = seg > 1e-6f ? (at - arc[k - 1]) / seg : 0.0f;
            badgeAt = {std::round(p[k - 1].x + (p[k].x - p[k - 1].x) * f), std::round(p[k - 1].y + (p[k].y - p[k - 1].y) * f)};
          }
        }
      }
      const float arrowFade = std::clamp(2.0f * fadeOut - 1.0f, 0.0f, 1.0f);  // IS.4: none on a hair
      if (arrowFade <= 0.0f) {
      } else if (cornerCount >= 2) {
        // CB.2: an orthogonal cable's flow arrows — at 1/3, 1/2 and 2/3 of its path, never on a corner, one on a
        // short cable (orthoArrows); none under the badge.
        const float ahw = 0.5f * d.w + 2.5f * us, alen = 1.7f * ahw;
        const OrthoArrows ar = orthoArrows(corners, cornerCount, d.corner, alen, std::max(reach, reachB));
        for (uint8_t k = 0; k < ar.n; ++k) {
          const Point2 dir = orthoVector(ar.a[k].dir);
          const Vec2 at{ar.a[k].at.x, ar.a[k].at.y};
          if (badge && std::fabs(at.x - badgeAt.x) < 0.5f * bw + alen && std::fabs(at.y - badgeAt.y) < 0.5f * bh + alen) continue;
          flowArrow(dl, at, {dir.x, dir.y}, ahw, ui::mulAlpha(d.col, d.alpha * arrowFade));
        }
      } else if (const float* arc = carc.data() + d.first; d.count >= 2 && arc[d.count - 1] >= 12.0f * (0.5f * d.w + 2.5f * us)) {
        // BR.wires: a flow arrow halfway along the rope (source → target), on its tangent there.
        const float half = 0.5f * arc[d.count - 1];
        uint32_t k = 1;
        while (k + 1 < d.count && arc[k] < half) ++k;
        const float seg = arc[k] - arc[k - 1], f = seg > 1e-6f ? (half - arc[k - 1]) / seg : 0.0f;
        const float dx = p[k].x - p[k - 1].x, dy = p[k].y - p[k - 1].y, l = std::sqrt(dx * dx + dy * dy);
        if (l > 1e-4f)
          flowArrow(dl, {p[k - 1].x + dx * f, p[k - 1].y + dy * f}, {dx / l, dy / l}, 0.5f * d.w + 2.5f * us, ui::mulAlpha(d.col, d.alpha * arrowFade));
      }
      if (badge) {
        {
          const Vec2 q = badgeAt;
          const ui::TextRun& run = badgeRun;
          const float px = badgePx;
          const ui::Rect r{q.x - std::round(0.5f * bw), q.y - std::round(0.5f * bh), q.x - std::round(0.5f * bw) + std::round(bw),
                           q.y - std::round(0.5f * bh) + std::round(bh)};
          dl.addRoundedRectFilled(r, 0.5f * bh, ui::mulAlpha(ui::scaleRgb(d.col, 0.22f), d.alpha));
          dl.addRoundedRectStroke(r, 0.5f * bh, ui::mulAlpha(d.col, d.alpha), std::max(1.0f, us));
          const float cap = std::round(0.727f * px);
          ui::TextSystem::drawRun(dl, run, {std::round(0.5f * (r.x0 + r.x1) - 0.5f * static_cast<float>(run.advance)), std::round(q.y + cap * 0.5f)},
                                  ui::mulAlpha(C.symbolText, d.alpha));
        }
      }
      if (d.cable != UINT32_MAX) ++st.cablesPainted;
      if (d.noPlugs) continue;  // CB.2: after the blocks (CableStage::Over)
      // (CB.2: an orthogonal cable's plug lies along its end segment.)
      cablePlug(dl, p[0], cableEndDirection(p, d.count, d.ortho ? 0.5f : reach), d.plugA, d.col, d.alpha, plugK);
      Vec2 back{-1.0f, 0.0f};
      // The far end's direction about one plug length in (the rope's last points, walked back).
      for (uint32_t k = d.count - 1; k-- > 0;) {
        const float dx = p[k].x - p[d.count - 1].x, dy = p[k].y - p[d.count - 1].y, dd = std::sqrt(dx * dx + dy * dy);
        if (dd >= (d.ortho ? 0.5f : reachB) || k == 0) {
          if (dd > 1e-4f) back = {dx / dd, dy / dd};
          break;
        }
      }
      cablePlug(dl, p[d.count - 1], back, d.plugB, d.col, d.alpha, plugK);
    }
  // 4. Light flowing along lit cables from source to target (additive, inside the tube).
  if (anyGlow && !far) {
    dl.setBlend(ui::BlendMode::Additive);
    const float period = std::max(48.0f * us, 16.0f * w), speed = 110.0f * us;
    const float phase = static_cast<float>(std::fmod(now * static_cast<double>(speed), static_cast<double>(period)));
    for (const CableDraw& d : cdraw) {
      const float g = d.glow * d.alpha;
      if (g <= 0.0f || d.plugsOnly) continue;
      cfade.resize(d.count);
      // A pulse per period: a smooth bump a quarter period wide (no trig per vertex).
      const float inv = 1.0f / period;
      for (uint32_t k = 0; k < d.count; ++k) {
        const float x = (carc[d.first + k] - phase) * inv;
        const float u = x - std::floor(x) - 0.5f;
        const float b = std::max(0.0f, 1.0f - 16.0f * u * u);
        cfade[k] = g * (0.18f + 0.82f * b * b);
      }
      const Rgba core = ui::lerp(d.col, ui::rgba(255, 255, 255), 0.45f);
      const float hw = 0.5f * d.w;
      const float o[3] = {0.7f * hw, 0.0f, -0.7f * hw};
      const Rgba c3[3] = {ui::withAlpha(core, 0), core, ui::withAlpha(core, 0)};
      cableRibbon(dl, cpts.data() + d.first, cnrm.data() + d.first, d.count, o, c3, 3, cfade.data());
    }
    dl.setBlend(ui::BlendMode::Alpha);
  }
}

namespace {
Rgba cableColour(const ui::Theme& th, const WireStyle& ws) noexcept {
  const auto& C = th.circuit;
  if (ws.error) return th.code.error;  // WI.2
  if (ws.boolean) return C.wireBool;
  if (ws.rate == WireRate::Const) return C.wireConst;
  if (ws.notes) return C.wireNotes;
  if (ws.modulation) return C.wireMod;
  return ws.rate == WireRate::Param ? C.wireParam : C.wireAudio;
}
}  // namespace

// As an orthogonal cable looks, along the wire's points (dashed: a thin line); the stretches of it in the clip.
void CircuitCanvas::Impl::paintCurve(ui::PaintContext& ctx, const SceneWire& sw, Rgba col, const ui::IRect& clip) {
  ui::DrawList& dl = ctx.dl;
  const ui::Theme& th = *ctx.res.theme;
  const float fade = cableFade();
  const float us = uiScale(), hw = 0.5f * std::max(1.0f, kOrthoTube * cableWidth()), feather = std::min(1.0f, 0.35f * hw), room = 4.5f * hw + 2.0f * us + 2.0f;
  const ui::Rect c = clip.toRect();
  float off[kTubeLanes];
  Rgba cols[kTubeLanes];
  leadProfile(col, hw, feather, fade, off, cols);
  pts.clear();
  for (uint32_t i = 0; i < sw.pointCount; ++i) {
    const Point2 q = self.scene()->points[sw.firstPoint + i];
    pts.push_back({devX(q.x), devY(q.y)});
  }
  auto seen = [&](Vec2 a, Vec2 b) {
    return std::max(a.x, b.x) >= c.x0 - room && std::min(a.x, b.x) <= c.x1 + room && std::max(a.y, b.y) >= c.y0 - room && std::min(a.y, b.y) <= c.y1 + room;
  };
  if (sw.dashed) {
    // A send: beside the signal's way and quieter; that of the selected mixer stands out. The dashes are counted from where it
    // goes: of several into one place they fall together.
    const uint32_t mixer = sw.fromPin < self.scene()->pins.size() ? self.scene()->pins[sw.fromPin].node : UINT32_MAX;
    const bool lit = mixer < nodeSel.size() && nodeSel[mixer] != 0;
    const float on = 6.0f * us, off0 = 5.0f * us, w = lit ? std::max(us, 1.4f * hw) : std::max({1.0f, 0.6f * us, 0.8f * hw});
    const Rgba quiet = lit ? col : ui::mulAlpha(ui::lerp(col, th.text.secondary, 0.65f), 0.38f * fade);
    const auto inside = [](float from, float by, float lo, float hi, float& t0, float& t1) {  // of from + by * t what is in lo … hi
      if (by == 0.0f) {
        if (from < lo || from > hi) t1 = -1.0f;
        return;
      }
      t0 = std::max(t0, std::min((lo - from) / by, (hi - from) / by)), t1 = std::min(t1, std::max((lo - from) / by, (hi - from) / by));
    };
    std::reverse(pts.begin(), pts.end());
    float phase = 0.0f;
    for (size_t i = 0; i + 1 < pts.size(); ++i) {
      const Vec2 a = pts[i], b = pts[i + 1];
      const float dx = b.x - a.x, dy = b.y - a.y, len = std::hypot(dx, dy);
      if (!(len > 0.0f)) continue;
      // The dashes in the clip alone: far in, a straight stretch across the song has tens of thousands. Each is where its number
      // puts it, whichever part is painted.
      float in = 0.0f, out = 1.0f;
      inside(a.x, dx, c.x0 - room, c.x1 + room, in, out);
      inside(a.y, dy, c.y0 - room, c.y1 + room, in, out);
      const float period = on + off0;
      for (int64_t k = static_cast<int64_t>((phase + in * len) / period); in < out; ++k) {
        const float start = static_cast<float>(k) * period - phase;
        if (start >= out * len) break;
        const float at = std::max(start, 0.0f), to = std::min(start + on, len);
        if (at >= to) continue;
        const Vec2 d[2] = {{a.x + dx * at / len, a.y + dy * at / len}, {a.x + dx * to / len, a.y + dy * to / len}};
        ui::smoothPolyline(dl, d, 2, quiet, w);
      }
      phase = std::fmod(phase + len, period);
    }
    return;
  }
  thread_local std::vector<Vec2> nrm;
  nrm.assign(pts.size(), {0.0f, -1.0f});
  for (size_t i = 0; i < pts.size(); ++i) {
    const Vec2 a = pts[i > 0 ? i - 1 : 0], b = pts[std::min(i + 1, pts.size() - 1)];
    if (const float l = std::hypot(b.x - a.x, b.y - a.y); l > 1e-4f) nrm[i] = {(b.y - a.y) / l, (a.x - b.x) / l};
  }
  auto stretches = [&](const float* o, const Rgba* c4, uint32_t lanes) {
    for (size_t i = 0; i + 1 < pts.size();) {
      if (!seen(pts[i], pts[i + 1])) {
        ++i;
        continue;
      }
      size_t to = i + 1;
      while (to + 1 < pts.size() && seen(pts[to], pts[to + 1])) ++to;
      cableRibbon(dl, pts.data() + i, nrm.data() + i, static_cast<uint32_t>(to - i + 1), o, c4, lanes);
      i = to;
    }
  };
  if (th.style.cable == ui::Theme::CableStyle::Glow && !sw.inactive && fade > 0.5f) {  // (as the cables' standing halo; many share a way: none far out)
    const float g = fade - 0.5f, halo = 2.0f * us * fade, o[5] = {4.5f * hw + halo, 1.6f * hw, 0.0f, -1.6f * hw, -4.5f * hw - halo};
    const Rgba c5[5] = {ui::withAlpha(col, 0), ui::setAlpha(col, 0.3f * g), ui::setAlpha(col, 0.65f * g), ui::setAlpha(col, 0.3f * g), ui::withAlpha(col, 0)};
    dl.setBlend(ui::BlendMode::Additive);
    stretches(o, c5, 5);
    dl.setBlend(ui::BlendMode::Alpha);
  }
  stretches(off, cols, kTubeLanes);
}

void CircuitCanvas::Impl::paintPorts(ui::PaintContext& ctx, Point2 w0, Point2 w1) {
  if ((orbits.empty() && sockets.empty()) || !scene) return;
  const Stage clocked(self, &Stats::portsMs);
  const ui::Theme& th = *ctx.res.theme;
  ui::DrawList& dl = ctx.dl;
  const float us = ctx.scale.factor;
  const CircuitScene& sc = *scene;
  const float pad = 3.0f * (kOrbitPortR + kOrbitGap) * 3.0f;
  struct PortDraw {
    Vec2 at;
    float r;
    Rgba col;
    bool input, hot, connected;
  };
  thread_local std::vector<PortDraw> draws;
  draws.clear();
  for (const OrbitRef& o : orbits) {
    // By its block first: where it is on the outline takes a sine, a cosine and up to two roots, and nearly all are elsewhere.
    const Outline& ol = sc.nodes[o.node].outline;
    const Point2 sh = shiftOf(o.node);
    const float out = pad + (kOrbitPortR + kOrbitGap) * nodeScale(o.node);
    const float ry = ol.ry > 0.0f ? ol.ry : ol.r;
    if ((ol.round ? ol.cx + ol.r : ol.x1) + sh.x < w0.x - out || (ol.round ? ol.cx - ol.r : ol.x0) + sh.x > w1.x + out ||
        (ol.round ? ol.cy + ry : ol.y1) + sh.y < w0.y - out || (ol.round ? ol.cy - ry : ol.y0) + sh.y > w1.y + out)
      continue;
    if (!showNode(o.node) || sc.nodes[o.node].hidden || bare(o.node)) continue;
    ++stats.portPlaces;
    const Point2 p = orbitPos(o, true);
    if (p.x < w0.x - pad || p.x > w1.x + pad || p.y < w0.y - pad || p.y > w1.y + pad) continue;
    const float r = kOrbitPortR * nodeScale(o.node) * s();
    if (r < 0.9f) continue;  // smaller than a pixel: the block's outline says it
    PortDraw d;
    d.at = {devX(p.x), devY(p.y)};
    d.r = r;
    d.input = sc.pins[o.pin].input;
    d.connected = o.endCount > 0;
    d.col = d.connected ? cableColour(th, sc.wires[cables[orbitEnds[o.firstEnd]].wire].style) : th.face.jackRing;
    d.hot = hover.kind == CanvasHit::Kind::Pin && hover.index == o.pin;
    draws.push_back(d);
  }
  // BR.patch-io: sockets, drawn as the ports are (where their node's layer has them now).
  for (const SocketRef& k : sockets) {
    const ScenePin& pin = sc.pins[k.pin];
    if (!pin.visible || !showNode(pin.node) || bare(pin.node)) continue;  // (MX.11; BR.Y: a sketch has its sockets)
    const Point2 sh = shiftOf(pin.node);
    const Point2 p{pin.x + sh.x, pin.y + sh.y};
    if (p.x < w0.x - pad || p.x > w1.x + pad || p.y < w0.y - pad || p.y > w1.y + pad) continue;
    const float r = kOrbitPortR * nodeScale(pin.node) * s();
    if (r < 0.9f) continue;
    PortDraw d;
    d.at = {devX(p.x), devY(p.y)};
    d.r = r;
    d.input = pin.socket == ScenePin::kSocketIn;
    d.connected = k.cable >= 0;
    d.col = d.connected ? cableColour(th, sc.wires[cables[static_cast<size_t>(k.cable)].wire].style) : th.face.jackRing;
    d.hot = hover.kind == CanvasHit::Kind::Pin && hover.index == k.pin;
    draws.push_back(d);
  }
  if (draws.empty()) return;
  // The outputs' soft glow (additive light around the disc).
  dl.setBlend(ui::BlendMode::Additive);
  for (const PortDraw& d : draws)
    if (!d.input) dl.addBlob(d.at, 2.6f * d.r + 2.0f * us, ui::setAlpha(d.col, d.connected ? 0.42f : 0.22f));
  dl.setBlend(ui::BlendMode::Alpha);
  for (const PortDraw& d : draws) {
    const float t = std::max(1.0f, 0.34f * d.r);
    if (d.hot) dl.addCircleStroke(d.at, d.r + t + 1.5f * us, th.circuit.hover, std::max(1.0f, std::round(1.5f * us)));
    if (d.input) {  // a hollow ring (a dark rim keeps it legible over a cable or a face)
      dl.addCircleStroke(d.at, d.r - 0.5f * t, ui::withAlpha(th.circuit.background, 200), t + 2.0f);
      dl.addCircleStroke(d.at, d.r - 0.5f * t, d.connected ? d.col : ui::mulAlpha(d.col, 0.85f), t);
    } else {  // a filled disc with a bright core
      dl.addCircleFilled(d.at, d.r + 1.0f, ui::withAlpha(th.circuit.background, 200));
      dl.addCircleFilled(d.at, d.r, d.connected ? d.col : ui::mulAlpha(d.col, 0.85f));
      dl.addCircleFilled(d.at, 0.45f * d.r, ui::lerp(d.col, ui::rgba(255, 255, 255), 0.75f));
    }
  }
}

void CircuitCanvas::Impl::paintPopups(ui::PaintContext& ctx) {
  if (!facesShown || faces.empty() || !scene) return;
  for (Hosted& h : faces) {
    if (!h.face || !h.face->popupRect() || scene->nodes[h.node].hidden) continue;
    const SceneNode& n = scene->nodes[h.node];
    const Point2 sh = shiftOf(h.node);
    FaceEnv env;
    env.theme = ctx.res.theme;
    env.uiScale = ctx.scale.factor;
    env.selected = h.node < nodeSel.size() && nodeSel[h.node] != 0;
    env.jacks = h.jacks;
    ui::FacePainter p(ctx.dl, {{std::round(devX(n.x + sh.x)), std::round(devY(n.y + sh.y))}, s() * h.scale});
    p.setText(ctx.res.text);
    h.face->paintPopup(p, env);
  }
}

void CircuitCanvas::paint(ui::PaintContext& ctx) {
  Impl& m = *impl_;
  m.retired.clear();  // TMM.7: faces a rebuild replaced (no handler of theirs runs during a paint)
  // BR.B: painting() for the host; the scene this paint started with stays alive to its end (`sc` below).
  struct Painting {
    Impl& m;
    explicit Painting(Impl& x) : m(x) { ++m.painting; }
    ~Painting() { --m.painting; }
  } painting(m);
  const std::shared_ptr<const CircuitScene> held = m.scene;
  m.facesRebuiltInPaint = false;
  const ui::Theme* theme = ctx.res.theme;
  if (!theme) return;
  const auto& C = theme->circuit;
  ui::DrawList& dl = ctx.dl;
  const ui::IRect r = rect();
  const ui::IRect clip = ui::intersect(ctx.clip, r);
  if (clip.empty()) return;
  if (std::exchange(m.glowAway, false) && m.glowTimer == 0) m.glowTimer = requestReadoutTimer();
  dl.pushClip(r.toRect());
  if (!m.noGround) dl.addRectFilled(clip.toRect(), C.background);
  ++m.stats.paints;
  Stats& st = m.stats;
  st.nodesPainted = st.nodesFromTiles = st.nodesStretched = st.nodesDirect = 0;
  st.wiresPainted = st.segmentsPainted = st.junctionsPainted = st.labelsPainted = st.boxNamesPainted = 0;
  st.chunksFromTiles = st.chunksStretched = st.chunksDirect = 0;
  st.facesPainted = st.faceLayersFromTiles = st.faceLayersStretched = st.faceLayersDirect = st.facePrimitives = 0;
  st.panelsPainted = 0;
  st.cablesPainted = st.cablesGlowing = 0;
  if (!m.scene) {
    dl.popClip();
    return;
  }
  const CircuitScene& sc = *m.scene;
  const float s = m.s(), us = ctx.scale.factor;
  const Lod lod = m.lod();

  // TH.2: the theme's background art (Theme::Style::background), in world space so it moves with the canvas, only over
  // the clip. Lines: a field of horizontal lines (at least 4 device px apart); Etched: faint nested squares and traces,
  // one motif per 480-unit tile (≈ 10 primitives per visible tile).
  if (theme->style.background != ui::Theme::BackgroundArt::None && !m.noGround) {
    const Point2 a0 = toWorld({static_cast<float>(clip.x), static_cast<float>(clip.y)});
    const Point2 a1 = toWorld({static_cast<float>(clip.right()), static_cast<float>(clip.bottom())});
    const float lw = std::max(1.0f, std::round(us));
    if (theme->style.background == ui::Theme::BackgroundArt::Lines) {
      const Rgba ink = ui::lerp(C.background, theme->accent.primary, 0.3f);
      float step = 6.0f;
      while (step * s < 4.0f * us) step *= 2.0f;
      for (float wy = std::ceil(a0.y / step) * step; wy <= a1.y; wy += step)
        dl.addHLine(static_cast<float>(clip.x), static_cast<float>(clip.right()), std::round(m.devY(wy)) + 0.5f * lw, ink, lw);
    } else {
      const Rgba ink = ui::lerp(C.background, C.wireAudio, 0.11f);
      constexpr float kTile = 480.0f;
      if (kTile * s >= 48.0f * us)
        for (float ty = std::floor(a0.y / kTile) * kTile; ty <= a1.y; ty += kTile)
          for (float tx = std::floor(a0.x / kTile) * kTile; tx <= a1.x; tx += kTile) {
            // A fixed pseudo-random place and size per tile (the same every frame).
            const auto h = static_cast<uint32_t>(static_cast<int32_t>(tx / kTile) * 73856093 ^ static_cast<int32_t>(ty / kTile) * 19349663);
            const float cx = tx + 120.0f + static_cast<float>(h % 240u), cy = ty + 120.0f + static_cast<float>((h >> 8) % 240u);
            const float big = 60.0f + static_cast<float>((h >> 16) % 50u);
            for (int k = 0; k < 5; ++k) {
              const float hr = (big - 12.0f * static_cast<float>(k)) * s;
              const ui::Vec2 c{m.devX(cx), m.devY(cy)};
              dl.addRoundedRectStroke({c.x - hr, c.y - hr, c.x + hr, c.y + hr}, 4.0f * s, ink, lw);
            }
            const float y0 = cy - big - 30.0f, x0 = tx + static_cast<float>((h >> 4) % 200u);
            for (int k = 0; k < 4; ++k)  // a short bundle of traces above the motif
              dl.addHLine(m.devX(x0), m.devX(x0 + 220.0f), std::round(m.devY(y0 + 7.0f * static_cast<float>(k))), ink, lw);
          }
    }
  }

  // Grid dots (Near), at least 24 device px apart.
  if (lod == Lod::Near && !m.noGround) {
    float step = 16.0f;
    while (step * s < 24.0f * us) step *= 2.0f;
    const float dot = std::max(1.0f, std::round(us));
    const Point2 w0 = toWorld({static_cast<float>(clip.x), static_cast<float>(clip.y)});
    const Point2 w1 = toWorld({static_cast<float>(clip.right()), static_cast<float>(clip.bottom())});
    for (float wy = std::ceil(w0.y / step) * step; wy <= w1.y; wy += step) {
      const float y = std::round(m.devY(wy));
      for (float wx = std::ceil(w0.x / step) * step; wx <= w1.x; wx += step) {
        const float x = std::round(m.devX(wx));
        dl.addRectFilled({x, y, x + dot, y + dot}, C.grid);
      }
    }
  }

  // TX.block-drag: blocks being dragged are painted in a second pass over the rest (the lifted pass: the view shifted by
  // their offset), with their cables last; the first pass leaves them out.
  const bool lifting = m.anyLift();
  m.paintPass = lifting ? 0 : -1;
  auto underlay = [&] {
    const Stage clocked(*this, &Stats::underlayMs);
    paintUnderlay(ctx);
  };
  auto nodeOverlay = [&] {
    const Stage clocked(*this, &Stats::overlayMs);
    paintNodeOverlay(ctx);
  };
  underlay();

  // Visible world rect (+ the margin of captions and AA).
  const Point2 vis0 = toWorld({static_cast<float>(clip.x), static_cast<float>(clip.y)});
  const Point2 vis1 = toWorld({static_cast<float>(clip.right()), static_cast<float>(clip.bottom())});

  // TMM.6: oversample regions under everything else: one opaque wash (mixed from the background and the signal colour,
  // so overlapping pieces read as one shape) behind exactly the region's members and their wires, and "×n" in the
  // title band above its first member, at every zoom where it fits.
  const Rgba wash = ui::lerp(C.background, C.wireAudio, 0.16f);
  for (const SceneRegion& rg : sc.regions) {
    if (rg.x1 < vis0.x || rg.x0 > vis1.x || rg.y1 < vis0.y || rg.y0 > vis1.y) continue;
    const float radius = std::max(1.0f, std::round(5.0f * s));
    for (uint32_t k = rg.firstRect; k < rg.firstRect + rg.rectCount; ++k) {
      const SceneRect& q = sc.regionRects[k];
      if (q.x1 < vis0.x || q.x0 > vis1.x || q.y1 < vis0.y || q.y0 > vis1.y) continue;
      const ui::Rect rr{std::round(m.devX(q.x0)), std::round(m.devY(q.y0)), std::round(m.devX(q.x1)), std::round(m.devY(q.y1))};
      if (rr.x1 - rr.x0 >= 1.0f && rr.y1 - rr.y0 >= 1.0f) dl.addRoundedRectFilled(rr, radius, wash);
    }
    const SceneRect& band = sc.regionRects[rg.firstRect];
    if (ctx.res.text && ctx.res.uiFonts) {
      ui::TextSystem& ts = *ctx.res.text;
      const ui::FontId font = ctx.res.uiFonts->small;
      const float px = static_cast<float>(ts.metrics(font).pixelSize);
      const float h = kRegionTitle * s;
      if (h >= px) {
        const float x0 = std::round(m.devX(band.x0)), y0 = std::round(m.devY(band.y0));
        const float padX = std::round(5.0f * us);
        // The title may run past the band to the right (a phase list): up to 4× the band's width.
        const int32_t avail = static_cast<int32_t>(4.0f * (m.devX(band.x1) - x0) - 2.0f * padX);
        const ui::TextRun run = ts.shapeTruncated(font, sc.strings[rg.text], avail);
        if (run.advance > 0) {
          const ui::Rect pillR{x0, y0, x0 + static_cast<float>(run.advance) + 2.0f * padX, y0 + h};
          dl.addRoundedRectFilled(pillR, radius, wash);
          const float baseline = std::round(y0 + h * 0.5f + 0.727f * px * 0.5f);
          ui::TextSystem::drawRun(dl, run, {x0 + padX, baseline}, C.wireAudio);
        }
      }
    }
  }
  const float pad = 4.0f / s + 2.0f;
  ui::TileAtlas* atlas = ctx.res.tiles;
  bool missing = false;
  const float thin = std::max(1.0f, std::round(us));
  // BR.wires (the user: "a lil bit thinner"): an audio trace 1 px at 100 %, 3 px at 200 % (rate reads by colour).
  const float thick = std::max(1.0f, std::floor(1.5f * us));
  // BR.wires: flow arrows along the traces at world multiples of a power-of-two spacing 140 … 280 px apart on screen
  // (wires sharing a run put theirs in the same places; a zoom halves or doubles the set, nothing slides), or one in
  // the middle of a run too short for any.
  const float arrowHw = 0.5f * thick + 3.0f * us;
  const float arrowStep = std::exp2(std::ceil(std::log2(140.0f * us / s)));
  auto arrows = [&](const SceneWire& sw, Rgba col, float t) {
    const float minLen = 4.0f * arrowHw, margin = 2.0f * arrowHw / s;
    for (uint32_t i = 0; i + 1 < sw.pointCount; ++i) {
      const Point2 a = sc.points[sw.firstPoint + i], b = sc.points[sw.firstPoint + i + 1];
      const bool horiz = a.y == b.y;
      const float ua = horiz ? a.x : a.y, ub = horiz ? b.x : b.y, sign = ub >= ua ? 1.0f : -1.0f;
      if (std::fabs(ub - ua) * s < minLen) continue;
      const Vec2 dir = horiz ? Vec2{sign, 0.0f} : Vec2{0.0f, sign};
      auto at = [&](float u) {
        return horiz ? Vec2{m.devX(u), snapCentre(m.devY(a.y), t)} : Vec2{snapCentre(m.devX(a.x), t), m.devY(u)};
      };
      const float lo = std::min(ua, ub) + margin, hi = std::max(ua, ub) - margin;
      bool any = false;
      for (float u = std::ceil(lo / arrowStep) * arrowStep; u <= hi; u += arrowStep) {
        flowArrow(dl, at(u), dir, arrowHw, col);
        any = true;
      }
      if (!any) flowArrow(dl, at(0.5f * (ua + ub)), dir, arrowHw, col);
    }
  };
  auto baseWireColour = [&](uint32_t w) {
    if (m.wireSel[w] || w == m.markedWire) return C.selected;
    if (m.hover.kind == CanvasHit::Kind::Wire && m.hover.index == w) return C.hover;
    const WireStyle& ws = sc.wires[w].style;
    if (ws.error) return theme->code.error;  // WI.2: cut from the compile
    if (ws.boolean) return m.wireLit[w] ? C.wireBoolLit : C.wireBool;
    if (ws.rate != WireRate::Const) {  // TMM.13-fix2 (M10): the Device view's palette (const: an off wire stays dim)
      if (ws.notes) return C.wireNotes;
      if (ws.modulation) return C.wireMod;
    }
    switch (ws.rate) {
      case WireRate::Const: return C.wireConst;
      case WireRate::Param: return C.wireParam;
      case WireRate::Audio: return C.wireAudio;
    }
    return C.wireParam;
  };
  // T4.15: an inactive part shown (Show Inactive) is drawn faint; selected or hovered it is drawn as usual.
  auto wireColour = [&](uint32_t w) {
    const Rgba c = baseWireColour(w);
    const bool emphasised = m.wireSel[w] || (m.hover.kind == CanvasHit::Kind::Wire && m.hover.index == w);
    return sc.wires[w].inactive && !emphasised ? ui::mulAlpha(c, kInactiveAlpha) : c;
  };
  auto strokeOf = [&](uint32_t v) {
    if (m.nodeSel[v]) return C.selected;
    if (m.hover.kind == CanvasHit::Kind::Node && m.hover.index == v) return C.hover;
    return sc.nodes[v].inactive ? ui::mulAlpha(C.symbolStroke, kInactiveAlpha) : C.symbolStroke;
  };
  auto dimIf = [&](uint32_t v, Rgba c) { return sc.nodes[v].inactive ? ui::mulAlpha(c, kInactiveAlpha) : c; };

  // One pass's nodes and wires (TX.block-drag: m.paintPass picks what it shows; w0 … w1 its visible world rect).
  auto layers = [&](Point2 w0, Point2 w1) {
  if (lod != Lod::Far) {
    if (m.paintPass >= 1) {  // the lifted blocks (TX.drag-grow: or a shift layer's nodes) and the wires between them
      m.visNodes.clear();
      m.boxNodes.clear();
      for (const uint32_t v : m.nodesOfLayer(static_cast<uint8_t>(m.paintPass))) {
        const SceneNode& n = sc.nodes[v];
        if (!n.hidden && n.x <= w1.x + pad && n.x + n.w >= w0.x - pad && n.y - 12.0f <= w1.y + pad && n.y + n.h >= w0.y - pad)
          (m.boxed(v) ? m.boxNodes : m.visNodes).push_back(v);
      }
      m.visSegs.clear();
      for (const uint32_t g : m.liftSegs)
        if (m.showWire(sc.segments[g].wire)) m.visSegs.push_back(g);
    } else {
      m.collectVisible(w0.x - pad, w0.y - pad, w1.x + pad, w1.y + pad);
      if (m.paintPass == 0) {
        std::erase_if(m.visNodes, [&](uint32_t v) { return m.lifted(v); });
        std::erase_if(m.visSegs, [&](uint32_t g) { return !m.showWire(sc.segments[g].wire); });
      }
    }
  }
  // ---- wires ----
  if (lod == Lod::Far) {
    if (m.paintPass >= 1) {  // the lifted blocks' outlines and their wires over the cached picture (or a shift layer's)
      const double ox = std::round(r.x - m.view.x * s), oy = std::round(r.y - m.view.y * s);
      for (const uint32_t g : m.liftSegs) {
        if (!m.showWire(sc.segments[g].wire)) continue;
        const Point2 a = sc.points[sc.segments[g].point], b = sc.points[sc.segments[g].point + 1];
        const float ax = static_cast<float>(ox + a.x * s), ay = static_cast<float>(oy + a.y * s);
        const float bx = static_cast<float>(ox + b.x * s), by = static_cast<float>(oy + b.y * s);
        if (a.y == b.y) dl.addHLine(std::min(ax, bx) - thin * 0.5f, std::max(ax, bx) + thin * 0.5f, ay, m.farWireCol, thin);
        else dl.addVLine(ax, std::min(ay, by) - thin * 0.5f, std::max(ay, by) + thin * 0.5f, m.farWireCol, thin);
      }
      for (const uint32_t v : m.nodesOfLayer(static_cast<uint8_t>(m.paintPass))) {
        const SceneNode& n = sc.nodes[v];
        if (m.faced(v) || n.hidden) continue;
        const ui::Rect rr{static_cast<float>(std::round(ox + n.x * s)), static_cast<float>(std::round(oy + n.y * s)),
                          static_cast<float>(std::round(ox + (n.x + n.w) * s)), static_cast<float>(std::round(oy + (n.y + n.h) * s))};
        if (rr.x1 > rr.x0 && rr.y1 > rr.y0) dl.addRectStroke(rr, m.farNodeCol, 1.0f);
      }
    } else {
      missing = m.paintFar(dl, *theme, clip, atlas, thin);
    }
  } else {
    // Whole wires (dashes and double lines follow the polyline), each once: the wires of the visible segments.
    uint32_t last = UINT32_MAX;
    for (const uint32_t sg : m.visSegs) {
      const uint32_t w = sc.segments[sg].wire;
      if (w == last) continue;
      last = w;
      const SceneWire& sw = sc.wires[w];
      if (sw.cable) continue;  // TX.cables: drawn over the blocks (paintCables)
      const WireStyle& ws = sw.style;
      // (FD.2: a lane cable's trace is twice an audio wire's.)
      const float t = ws.lanes != 0 ? 2.0f * thick : (!ws.boolean && ws.rate == WireRate::Audio) ? thick : thin;
      const Rgba col = wireColour(w);
      m.pts.clear();
      for (uint32_t i = 0; i < sw.pointCount; ++i) {
        const Point2 q = sc.points[sw.firstPoint + i];
        m.pts.push_back({snapCentre(m.devX(q.x), ws.poly ? thin : t), snapCentre(m.devY(q.y), ws.poly ? thin : t)});
      }
      // Snapping keeps each segment axis-aligned (the same coordinate snaps the same way).
      if (sw.curve) {  // IS.4
        m.paintCurve(ctx, sw, col, clip);
        ++st.wiresPainted;
        continue;
      }
      auto strokePath = [&](const std::vector<Vec2>& path, float width) {
        float phase = 0.0f;
        for (size_t i = 0; i + 1 < path.size(); ++i) {
          if (ws.modulation) dashedSegment(dl, path[i], path[i + 1], col, width, 6.0f * us, 4.0f * us, phase);
          else crispSegment(dl, path[i], path[i + 1], col, width);
          ++st.segmentsPainted;
        }
      };
      if (ws.poly) {
        const float gap = (!ws.boolean && ws.rate == WireRate::Audio) ? 2.0f * thin : thin;
        const float d = std::round((gap + thin) * 0.5f);
        offsetPolyline(m.pts, d, m.offA);
        offsetPolyline(m.pts, -d, m.offB);
        strokePath(m.offA, thin);
        strokePath(m.offB, thin);
      } else {
        strokePath(m.pts, t);
      }
      arrows(sw, col, ws.poly ? thin : t);
      ++st.wiresPainted;
    }
    // Junction dots.
    const float dotR = std::max(2.0f, 2.5f * us);
    for (size_t i = 0; i < sc.junctions.size(); ++i) {
      const Point2 j = sc.junctions[i];
      if (j.x < w0.x - pad || j.x > w1.x + pad || j.y < w0.y - pad || j.y > w1.y + pad) continue;
      const uint32_t w = sc.junctionWire[i];
      if (!m.showWire(w)) continue;  // TX.block-drag
      const WireStyle& ws = sc.wires[w].style;
      const float t = ws.poly ? thin : ((!ws.boolean && ws.rate == WireRate::Audio) ? thick : thin);
      dl.addCircleFilled({snapCentre(m.devX(j.x), t), snapCentre(m.devY(j.y), t)}, ws.poly ? dotR + thin : dotR, wireColour(w));
      ++st.junctionsPainted;
    }
  }

  // ---- CB.2: the signal cables, under the blocks (user 2026-12-09: "if you drag a module on top of the cable it should
  // just sit on top of the cabling") — over the containers' backdrops (paintUnderlay) and the traces. One batch for the
  // canvas's level; a level nested in faces: before that level's faces, below.
  const int8_t cableWhich = lifting ? 0 : -1;
  if (m.paintPass <= 0) m.paintCables(ctx, w0, w1, cableWhich, Impl::CableStage::Under, 0);

  // ---- nodes ----
  if (lod == Lod::Far) {
    // The selection and the hovered node over the cached picture (the chunks hold the unselected look).
    const double ox = std::round(r.x - m.view.x * s), oy = std::round(r.y - m.view.y * s);
    auto outline = [&](uint32_t v, Rgba col) {
      if (m.faced(v)) return;  // TMM.4: a face shows its own selection / hover
      const SceneNode& n = sc.nodes[v];
      const ui::Rect rr{static_cast<float>(std::round(ox + n.x * s)), static_cast<float>(std::round(oy + n.y * s)),
                        static_cast<float>(std::round(ox + (n.x + n.w) * s)), static_cast<float>(std::round(oy + (n.y + n.h) * s))};
      if (rr.x1 > rr.x0 && rr.y1 > rr.y0) dl.addRectStroke(rr, col, 1.0f);
    };
    for (const uint32_t v : m.selection.nodes)
      if (v < sc.nodes.size() && !sc.nodes[v].hidden && m.showNode(v)) outline(v, C.selected);
    if (m.hover.kind == CanvasHit::Kind::Node && m.showNode(m.hover.index)) outline(m.hover.index, C.hover);
    for (const uint32_t w : m.selection.wires)
      if (w < sc.wires.size() && m.showWire(w) && !(m.paintPass >= 1 && sc.wires[w].cable)) m.farWire(dl, w, ox, oy, s, thin, C.selected);
    if (m.hover.kind == CanvasHit::Kind::Wire && m.hover.index < sc.wires.size() && m.showWire(m.hover.index) &&
        !(m.paintPass >= 1 && sc.wires[m.hover.index].cable))
      m.farWire(dl, m.hover.index, ox, oy, s, thin, C.hover);
  } else {
    const float stubT = std::max(1.0f, std::round(strokeWidth(s)));
    // Pin stubs (crisp, snapped like the wires); T5.x-circuit-chain: only from Near when the view asks.
    for (const uint32_t v : m.visNodes) {
      if (m.stubsNearOnly && lod != Lod::Near) break;
      if (m.faced(v)) continue;  // TMM.4: the face draws its jacks
      const SceneNode& n = sc.nodes[v];
      const Rgba col = strokeOf(v);
      for (uint32_t k = 0; k < n.pinCount; ++k) {
        const ScenePin& pin = sc.pins[n.firstPin + k];
        if (!pin.visible || pin.stub <= 0.0f) continue;
        const float y = snapCentre(m.devY(pin.y), stubT);
        const float x0 = m.devX(pin.x), x1 = m.devX(pin.input ? pin.x + pin.stub : pin.x - pin.stub);
        dl.addHLine(std::min(x0, x1), std::max(x0, x1), y, col, stubT);
      }
    }
    // T4.16c: the hovered pin (a press there starts a wire in the editor) is ringed in the hover colour.
    if (m.hover.kind == CanvasHit::Kind::Pin && m.hover.index < sc.pins.size()) {
      const ScenePin& pin = sc.pins[m.hover.index];
      if (pin.visible && !pin.orbit && pin.socket == 0 && m.showNode(pin.node)) {  // TX.orbit-ports: a port shows its own hover (paintPorts)
        const float rr = std::max(3.0f, std::round(3.0f * us));
        dl.addCircleStroke({m.devX(pin.x), m.devY(pin.y)}, rr, C.hover, std::max(1.0f, std::round(1.5f * us)));
      }
    }
    // Bodies: from tiles (two quads), else directly. Tile quads are grouped per page and layer to keep draw commands
    // few: bodies never overlap, so the order between them does not matter.
    struct Quad {
      uint32_t page;
      uint8_t layer;
      ui::Rect r;
      Vec2 uv0, uv1;
      Rgba col;
    };
    thread_local std::vector<Quad> quads;
    quads.clear();
    for (const uint32_t v : m.visNodes) {
      if (m.faced(v)) continue;  // TMM.4: drawn as its face (below)
      const SceneNode& n = sc.nodes[v];
      const SymbolSpec& spec = sc.specs[n.spec];
      const Vec2 o{std::round(m.devX(n.x)), std::round(m.devY(n.y))};
      const Rgba fillCol = dimIf(v, fillColour(*theme, spec.symbol)), strokeCol = strokeOf(v);
      bool drawn = false;
      if (atlas) {
        auto it = m.tiles.find(spec.bodyKey);
        if (it != m.tiles.end() && !it->second.failed && atlas->valid(it->second.fill) && atlas->valid(it->second.stroke)) {
          const BodyTile& t = it->second;
          const float k = s / t.scale;  // 1 when current; stretched while zooming
          const float inv = atlas->uvScale();
          for (int layer = 0; layer < 2; ++layer) {
            const ui::TileAtlas::Tile& tile = layer == 0 ? t.fill : t.stroke;
            atlas->touch(tile.page);
            const float x = o.x - t.margin * k, y = o.y - t.margin * k;
            quads.push_back({tile.page, static_cast<uint8_t>(layer),
                             {x, y, x + static_cast<float>(tile.w) * k, y + static_cast<float>(tile.h) * k},
                             {static_cast<float>(tile.x) * inv, static_cast<float>(tile.y) * inv},
                             {static_cast<float>(tile.x + tile.w) * inv, static_cast<float>(tile.y + tile.h) * inv},
                             layer == 0 ? fillCol : strokeCol});
          }
          drawn = true;
          if (t.scale == s) ++st.nodesFromTiles;
          else {
            ++st.nodesStretched;
            missing = true;
          }
        } else if (it == m.tiles.end() || !(it->second.failed && it->second.scale == s)) {
          missing = true;
        }
      }
      if (!drawn) {
        paintBody(dl, spec, o, s, Layer::Fill, fillCol);
        paintBody(dl, spec, o, s, Layer::Stroke, strokeCol);
        ++st.nodesDirect;
      }
      ++st.nodesPainted;
    }
    std::stable_sort(quads.begin(), quads.end(), [](const Quad& a, const Quad& b) {
      return a.page != b.page ? a.page < b.page : a.layer < b.layer;
    });
    for (const Quad& q : quads) dl.addImage(ui::TileAtlas::texture(q.page), q.r, q.uv0, q.uv1, q.col);
    // Subcircuit title bands, over the bodies (a third colour the two tile layers do not carry).
    for (const uint32_t v : m.visNodes) {
      const SceneNode& n = sc.nodes[v];
      if (sc.specs[n.spec].symbol != Symbol::Subcircuit || m.faced(v)) continue;
      const Vec2 o{std::round(m.devX(n.x)), std::round(m.devY(n.y))};
      const float bw = std::max(1.0f, std::round(strokeWidth(s)));
      const float x0 = o.x + std::round(8.0f * s) + bw, x1 = o.x + std::round((n.w - 8.0f) * s) - bw;
      const float y0 = o.y + bw, y1 = o.y + std::round(16.0f * s) - std::ceil(bw * 0.5f);
      if (x1 > x0 && y1 > y0) dl.addRectFilled({x0, y0, x1, y1}, dimIf(v, C.subcircuitTitle));
    }
    // MX.11: nodes too small on screen for their detail: their outlines (a faced one: paintFaces).
    for (const uint32_t v : m.boxNodes)
      if (!m.faced(v)) m.boxOutline(dl, v, strokeOf(v), *theme, ctx.res.text);
  }

  // ---- TMM.4: faces, at every level of detail ----
  if (m.maxLevel == 0 || m.paintPass >= 1) {
    m.paintFaces(ctx, clip, atlas, missing);
  } else {
    for (int level = 0; level <= m.maxLevel && !m.facesRebuiltInPaint; ++level) {
      if (level > 0) m.paintCables(ctx, w0, w1, cableWhich, Impl::CableStage::Under, static_cast<uint8_t>(level));  // CB.2: on the faces below
      m.paintFaces(ctx, clip, atlas, missing, level);
    }
  }
  if (m.facesRebuiltInPaint) {  // BR.B: what follows reads the faces and the scene's indices: the next frame paints
    dl.popClip();
    m.repaintNext = true;
    requestFrame();
    return;
  }

  // ---- TX.mod-all: wires that end on a face's control, over the face ----
  // The scene wire stops on the block's edge (its last point); from there the wire goes on, straight into the face and
  // across to the control as the face places it now (a handle moves with its value, a panel's control with its layout),
  // and stops at the control's rim with a plug dot. A control not shown now (another band selected): a socket at the
  // edge. Drawn in the wire's own colour and style (hover and selection follow the wire), at every level of detail.
  if (m.facesShown && !m.faces.empty() && !m.controlWires.empty()) {
    const bool far = lod == Lod::Far;  // the Far picture's wires: thin, in its one colour (selection / hover over it)
    const float t = far ? thin : thick;
    for (const uint32_t w : m.controlWires) {
      if (w >= sc.wires.size()) continue;
      const SceneWire& sw = sc.wires[w];
      if (sw.control == UINT32_MAX || sw.cable || sw.hidden || sw.pointCount < 2 || sw.toPin >= sc.pins.size() || !m.showWire(w)) continue;
      const uint32_t v = sc.pins[sw.toPin].node;
      if (!m.faced(v) || m.boxed(v)) continue;
      const SceneNode& n = sc.nodes[v];
      if (n.hidden || n.x > w1.x + pad || n.x + n.w < w0.x - pad || n.y > w1.y + pad || n.y + n.h < w0.y - pad) continue;
      const auto& hosted = m.faces[static_cast<size_t>(m.faceOf[v])];
      if (!hosted.face) continue;  // (a plain plate now)
      const Face& f = *hosted.face;
      const float fk = hosted.scale;  // TX.resize: the face's units on a scaled node
      const Point2 e = sc.points[sw.firstPoint + sw.pointCount - 1];
      const bool emphasised = m.wireSel[w] || (m.hover.kind == CanvasHit::Kind::Wire && m.hover.index == w);
      const Rgba col = far && !emphasised ? m.farWireCol : wireColour(w);
      const float plugR = std::max(1.0f, std::round(2.5f * us * std::min(1.0f, 1.25f * s)));  // small far out
      const std::optional<ControlAnchor> a = f.controlAnchor(sc.strings[sw.control]);
      if (!a) {
        dl.addCircleFilled({snapCentre(m.devX(e.x), t), snapCentre(m.devY(e.y), t)}, plugR + t, col);
        continue;
      }
      // E → (along the entry direction to the control's row / column) → the control, the last leg cut at its rim.
      const Point2 c{n.x + a->at.x * fk, n.y + a->at.y * fk};
      const bool vertical = std::fabs(e.y - n.y) < 0.5f || std::fabs(e.y - (n.y + n.h)) < 0.5f;  // a top / bottom entry
      Point2 path[3] = {e, vertical ? Point2{e.x, c.y} : Point2{c.x, e.y}, c};
      uint32_t count = 3;
      if (path[1].x == path[2].x && path[1].y == path[2].y) count = 2;
      // Stop `radius` short of the control along the path (a last leg shorter than that — the control moved a little
      // since the layout — goes, and the one before it is cut).
      for (float rest = a->radius * fk; rest > 0.0f && count >= 2;) {
        const float dx = path[count - 1].x - path[count - 2].x, dy = path[count - 1].y - path[count - 2].y;
        const float len = std::sqrt(dx * dx + dy * dy);
        if (len > rest) {
          path[count - 1] = {path[count - 1].x - dx / len * rest, path[count - 1].y - dy / len * rest};
          break;
        }
        rest -= len;
        if (count == 2) {
          path[1] = path[0];
          break;
        }
        --count;
      }
      float phase = 0.0f;
      for (uint32_t i = 0; i + 1 < count; ++i) {
        const Vec2 p0{snapCentre(m.devX(path[i].x), t), snapCentre(m.devY(path[i].y), t)};
        const Vec2 p1{snapCentre(m.devX(path[i + 1].x), t), snapCentre(m.devY(path[i + 1].y), t)};
        if (sw.style.modulation && !far) dashedSegment(dl, p0, p1, col, t, 6.0f * us, 4.0f * us, phase);
        else crispSegment(dl, p0, p1, col, t);
      }
      const Point2 end = path[count - 1];
      dl.addCircleFilled({snapCentre(m.devX(end.x), t), snapCentre(m.devY(end.y), t)}, plugR, col);
    }
  }

  // ---- IS.8b: the names in plain boxes, at every zoom ----
  if (ctx.res.text && ctx.res.uiFonts && !m.boxNames.empty()) {
    ui::TextSystem& ts = *ctx.res.text;
    const uint32_t face = ts.faceOf(ctx.res.uiFonts->small);
    const float size = static_cast<float>(ts.metrics(ctx.res.uiFonts->small).pixelSize) / us;  // (at zoom 1 the other labels')
    for (const uint32_t i : m.boxNames) {
      if (size * s < kLeastName * us) break;
      const SceneLabel& lb = sc.labels[i];
      const SceneNode& n = sc.nodes[lb.node];
      if (n.x > w1.x || n.x + n.w < w0.x || n.y > w1.y || n.y + n.h < w0.y) continue;
      if (!m.showNode(lb.node) || m.boxed(lb.node) || m.faced(lb.node)) continue;
      const std::string& name = sc.strings[lb.text];
      const float x0 = m.devX(lb.x0), room = std::floor(m.devX(lb.x1) - x0);
      ui::FacePainter p(dl, {{x0 + 0.5f * room, m.devY(lb.y)}, s});
      p.setText(&ts, face);
      const float w = p.textWidth(name, size) * s;
      p.text({0.0f, 0.0f}, name, w > room ? size * room / w : size, dimIf(lb.node, C.symbolText));
      ++st.boxNamesPainted;
    }
  }
  // ---- labels ----
  if (lod == Lod::Near && ctx.res.text && ctx.res.uiFonts) {
    ui::TextSystem& ts = *ctx.res.text;
    const ui::FontId font = ctx.res.uiFonts->small;
    const uint32_t px = ts.metrics(font).pixelSize;
    const float cap = std::round(0.727f * static_cast<float>(px));
    const bool pins = m.view.zoom >= kPinLabelZoom;
    for (const SceneLabel& lb : sc.labels) {
      if (lb.role == SceneLabel::Role::Pin && !pins) continue;
      if (m.boxName(lb)) continue;  // IS.8b: above
      if (lb.node != UINT32_MAX ? !m.showNode(lb.node) || m.boxed(lb.node) : m.paintPass >= 1) continue;  // TX.block-drag; MX.11
      if (lb.node != UINT32_MAX && lb.role != SceneLabel::Role::Caption && m.faced(lb.node)) continue;  // TMM.4: label-free
      if (lb.node != UINT32_MAX && lb.node < m.nodeStamp.size()) {
        const SceneNode& n = sc.nodes[lb.node];
        if (n.x > w1.x + pad || n.x + n.w < w0.x - pad || n.y - 12 > w1.y + pad || n.y + n.h < w0.y - pad) continue;
      } else if (lb.y < w0.y - 16 || lb.y > w1.y + 16 || lb.x0 > w1.x) {
        continue;
      }
      const std::string& text = sc.strings[lb.text];
      const float x0 = m.devX(lb.x0), x1 = m.devX(lb.x1);
      const int32_t avail = static_cast<int32_t>(x1 - x0);
      if (avail <= 0) continue;
      const ui::TextRun run = ts.shape(font, text);
      if (run.advance > avail && lb.role != SceneLabel::Role::Comment) continue;  // does not fit: hidden, not cut
      float x = x0;
      if (lb.align == SceneLabel::Align::Center) x = x0 + static_cast<float>(avail - run.advance) * 0.5f;
      else if (lb.align == SceneLabel::Align::Right) x = x1 - static_cast<float>(run.advance);
      const float baseline = std::round(m.devY(lb.y) + cap * 0.5f);
      Rgba col = C.symbolText;
      if (lb.role == SceneLabel::Role::Caption || lb.role == SceneLabel::Role::Pin) col = C.pinText;
      // TMM.13-fix2 (MM review contrast table: 4.35:1): a face's name is its only title — lifted halfway to the symbols' text.
      if (lb.role == SceneLabel::Role::Caption && lb.node != UINT32_MAX && m.faced(lb.node)) col = ui::lerp(C.pinText, C.symbolText, 0.5f);
      if (lb.role == SceneLabel::Role::Comment) col = C.comment;
      if (lb.node != UINT32_MAX && lb.node < sc.nodes.size()) col = dimIf(lb.node, col);
      const ui::ClipRect tc{std::max(clip.x, static_cast<int32_t>(std::floor(x0))), clip.y,
                            std::min(clip.right(), static_cast<int32_t>(std::ceil(x1)) + (lb.role == SceneLabel::Role::Comment ? 4096 : 0)),
                            clip.bottom()};
      ui::TextSystem::drawRunClipped(dl, run, {std::round(x), baseline}, col, tc);
      ++st.labelsPainted;
    }
  }

  // M4 review M15: below Near the terminals (inputs, params, sources, outputs, exports) keep their names, in small
  // pills over their symbols; a pill that would overlap one already placed is left out.
  // TMM.13-fix2 (MM review "UI and aesthetic" 10): not while the faces are drawn smaller than three pill rows — the
  // names ("note", "y") then outweighed the faces they name; the faces' own sockets and the wires say it there.
  bool facesTiny = false;
  if (lod != Lod::Near && m.facesShown && !m.faces.empty()) {
    float tallest = 0.0f;
    for (const auto& h : m.faces)
      if (!h.panel) tallest = std::max(tallest, h.face ? h.face->worldSize().y * h.scale * s : static_cast<float>(sc.nodes[h.node].h * s));
    facesTiny = tallest > 0.0f && tallest < 3.0f * ctx.scale.exact(13.0f);
  }
  if (lod != Lod::Near && !facesTiny && m.view.zoom >= m.pillMinZoom && ctx.res.text && ctx.res.uiFonts) {
    ui::TextSystem& ts = *ctx.res.text;
    const ui::FontId font = ctx.res.uiFonts->small;
    const float pillPad = std::round(ctx.scale.exact(3.0f)), lh = std::round(ctx.scale.exact(13.0f));
    std::vector<ui::Rect> placed;
    for (const SceneLabel& lb : sc.labels) {
      if (lb.role != SceneLabel::Role::Title || lb.node >= sc.nodes.size() || !m.showNode(lb.node)) continue;
      const SceneNode& n = sc.nodes[lb.node];
      const Symbol sym = sc.specs[n.spec].symbol;
      if (sym != Symbol::Input && sym != Symbol::Param && sym != Symbol::Source && sym != Symbol::Output && sym != Symbol::Export)
        continue;
      const float cx = m.devX(n.x + n.w * 0.5f), cy = m.devY(n.y + n.h * 0.5f);
      if (cx < static_cast<float>(clip.x) - 200.0f || cx > static_cast<float>(clip.right()) + 200.0f || cy < static_cast<float>(clip.y) - lh ||
          cy > static_cast<float>(clip.bottom()) + lh)
        continue;
      const ui::TextRun run = ts.shape(font, sc.strings[lb.text]);
      const float w = static_cast<float>(run.advance) + 2.0f * pillPad;
      // Inputs read leftwards from their symbol, outputs rightwards (the pill's inner edge at the symbol's centre).
      const bool left = sym == Symbol::Input || sym == Symbol::Param || sym == Symbol::Source;
      const float x0 = std::round(left ? cx - w : cx), y0 = std::round(cy - lh * 0.5f);
      const ui::Rect box{x0, y0, x0 + w, y0 + lh};
      bool free = true;
      for (const ui::Rect& q : placed) free = free && (box.x1 <= q.x0 || q.x1 <= box.x0 || box.y1 <= q.y0 || q.y1 <= box.y0);
      if (!free) continue;
      placed.push_back(box);
      dl.addRoundedRectFilled(box, ctx.scale.exact(2.0f), ui::withAlpha(theme->surface.sunken, 225));
      // (SW.U2: the chrome's text on the chrome's sunken pill: Cream Board's pill is light)
      ui::TextSystem::drawRun(dl, run, {x0 + pillPad, std::round(y0 + lh - std::round(ctx.scale.exact(3.5f)))}, dimIf(lb.node, theme->text.primary));
      ++st.labelsPainted;
    }
  }

  };  // layers

  layers(vis0, vis1);
  // ---- TX.cables: over everything of the scene (near / mid; far: in the chunks) — the ropes; CB.2: of the signal
  // cables (drawn under the blocks, above) their plugs ----
  m.paintCables(ctx, vis0, vis1, lifting ? 0 : -1, Impl::CableStage::Over);
  m.paintPorts(ctx, vis0, vis1);  // TX.orbit-ports: over the cables' plugs
  nodeOverlay();

  // ---- TX.block-drag: the lifted pass (TX.drag-grow: after a pass per shift layer) ----
  if (lifting) {
    thread_local std::vector<uint32_t> baseVis;
    baseVis = m.visNodes;
    const View unshifted = m.view;
    auto shift = [&](Point2 o) {
      m.view = unshifted;
      m.view.x -= static_cast<double>(o.x), m.view.y -= static_cast<double>(o.y);
    };
    // One moved layer's parts: the host's underlay, its nodes and wires, the host's overlay of them.
    auto underlayPass = [&](uint8_t k) {
      m.paintPass = static_cast<int8_t>(k);
      shift(m.layerOffset(k));
      underlay();
      m.view = unshifted;
    };
    auto layerPass = [&](uint8_t k) {
      m.paintPass = static_cast<int8_t>(k);
      shift(m.layerOffset(k));
      layers(toWorld({static_cast<float>(clip.x), static_cast<float>(clip.y)}),
             toWorld({static_cast<float>(clip.right()), static_cast<float>(clip.bottom())}));
      nodeOverlay();
      m.view = unshifted;
      for (const uint32_t v : m.visNodes) baseVis.push_back(v);  // what onFrame builds tiles for: every pass's nodes
    };
    for (uint8_t k = 0; k < m.shiftOffsets.size(); ++k) {
      underlayPass(static_cast<uint8_t>(kShiftLayer0 + k));
      layerPass(static_cast<uint8_t>(kShiftLayer0 + k));
    }
    if (!m.dragNodes.empty()) underlayPass(1);
    // The traces with ends in different layers: a Z from end to end (their route is laid out again by the drop).
    for (const uint32_t w : m.liftHalf) {
      const SceneWire& sw = sc.wires[w];
      Point2 a = sc.points[sw.firstPoint], b = sc.points[sw.firstPoint + sw.pointCount - 1];
      const Point2 oa = m.shiftOf(wireEnd(sc, sw, false)), ob = m.shiftOf(wireEnd(sc, sw, true));
      a = {a.x + oa.x, a.y + oa.y};
      b = {b.x + ob.x, b.y + ob.y};
      const WireStyle& ws = sw.style;
      const float t = lod == Lod::Far || ws.boolean || ws.rate != WireRate::Audio ? thin : thick;
      const Rgba col = lod == Lod::Far ? m.farWireCol : wireColour(w);
      const Vec2 da{snapCentre(m.devX(a.x), t), snapCentre(m.devY(a.y), t)}, db{snapCentre(m.devX(b.x), t), snapCentre(m.devY(b.y), t)};
      const float mx = snapCentre((da.x + db.x) * 0.5f, t);
      crispSegment(dl, da, {mx, da.y}, col, t);
      crispSegment(dl, {mx, da.y}, {mx, db.y}, col, t);
      crispSegment(dl, {mx, db.y}, db, col, t);
    }
    if (!m.dragNodes.empty()) layerPass(1);
    if (m.dragCopies) shift(m.dragOffset);  // IS.7a: the cables inside them, where the copies are
    m.paintCables(ctx, m.dragCopies ? toWorld({static_cast<float>(clip.x), static_cast<float>(clip.y)}) : vis0,
                  m.dragCopies ? toWorld({static_cast<float>(clip.right()), static_cast<float>(clip.bottom())}) : vis1, 1);  // their cables over everything (they plug into the moved blocks)
    m.view = unshifted;
    for (uint8_t k = 0; k < m.shiftOffsets.size(); ++k) {
      m.paintPass = static_cast<int8_t>(kShiftLayer0 + k);
      m.paintPorts(ctx, vis0, vis1);  // TX.orbit-ports: the moved blocks' ports (at their offset)
    }
    m.paintPass = 1;
    m.paintPorts(ctx, vis0, vis1);
    m.visNodes = baseVis;
    m.paintPass = -1;
  }

  // ---- rubber band ----
  if (m.mode == Impl::DragMode::Band && m.tracker.moved) {
    const ui::IRect band = drag::rubberBand(m.tracker.press, m.tracker.last);
    dl.addRectFilled(band.toRect(), C.rubberBand);
    dl.addRectStroke(band.toRect(), C.rubberBandEdge, 1.0f);
  }
  paintOverlay(ctx);
  m.paintPopups(ctx);  // TX.orbit-ports: faces' floating panels over everything
  dl.popClip();
  if (missing && !m.zooming) {
    if (atlas) m.tilesWanted = true;
    requestFrame();  // TX.panel-faces: also a panel's layout at this zoom (onFrame, without an atlas too)
  }
  if (m.facesWait) requestFrame();
}

void CircuitCanvas::onFrame(double now) {
  Impl& m = *impl_;
  if (m.repaintNext) {  // BR.B: a paint stopped by a rebuild under it
    m.repaintNext = false;
    markDirty();
  }
  if (std::exchange(m.plainNode, false)) {
    m.chunks.clear();
    m.chunkScale = 0.0f;
  }
  if (std::exchange(m.facesWait, false)) markDirty();  // sparse: the next kFacesPerFrame faces
  else if (std::exchange(m.facesNew, false) && onFacesMade) onFacesMade();
  m.stepOrbits(now);  // TX.orbit-ports: the ports' slides (frames only while one slides); before the cables' step
  m.stepCables(now);  // TX.cables: the swing (frames only while a cable is awake)
  m.stepLoose(now);   // TX.node-menu-fix1: the cable being drawn out
  if (m.pumpWanted) m.pumpFaces();  // TX.panel-faces: a face's own work (a panel's widgets)
  if (m.scene && !m.zooming && m.prepareFaces()) markDirty();  // TX.panel-faces: a panel laid out at the settled zoom
  if (!m.scene || m.zooming || !m.tilesWanted || !tree() || !tree()->resources() || !tree()->resources()->tiles) return;
  m.tilesWanted = false;
  ui::TileAtlas& atlas = *tree()->resources()->tiles;
  const bool built = m.lod() == Lod::Far ? m.buildFarChunks(atlas) : m.buildVisibleTiles(atlas);
  (void)m.buildFaceTiles(atlas);  // TMM.4: a few tiles per face type (all at once: they are small)
  m.redrawFaces();
  if (built) markDirty();
  if (m.tilesWanted) requestFrame();
}

void CircuitCanvas::onTimer(uint32_t id) {
  Impl& m = *impl_;
  if (id == m.faceTimer && id != 0) {  // TMM.4: the faces' readout poll (OP.2)
    m.faceTimer = 0;
    m.pollFaces();
    return;
  }
  if (id == m.glowTimer && id != 0) {  // TX.cables: the glow's readout poll (OP.2)
    m.glowTimer = 0;
    m.pollCables();
    return;
  }
  if (id == m.pumpTimer && id != 0) {  // TX.panel-faces: a face's own timer is due
    m.pumpTimer = 0;
    m.pumpDue = std::numeric_limits<double>::infinity();
    m.pumpFaces();
    return;
  }
  if (id == m.sweepTimer && id != 0) {
    m.sweepTimer = 0;
    m.sweepFaces();
    return;
  }
  if (id != m.settleTimer) return;
  m.settleTimer = 0;
  m.setZooming(false);
  markDirty();  // the settled frame: stale tiles are wanted again (paint asks for the build)
  requestFrame();  // CB.1: … and the faces prepare at the settled zoom (onFrame) whether or not anything else animates
}

// ---- input ----------------------------------------------------------------------------------------------------------

CircuitCanvas::FacesDone::FacesDone(CircuitCanvas& c, const ui::PointerEvent& e, bool done) noexcept : c_(c), prev_(c.impl_->facesDoneFor) {
  if (done) c.impl_->facesDoneFor = &e;
}
CircuitCanvas::FacesDone::~FacesDone() { c_.impl_->facesDoneFor = prev_; }

void CircuitCanvas::beginBand(const ui::PointerEvent& e) {
  Impl& m = *impl_;
  m.tracker.begin(e);
  m.mode = Impl::DragMode::Band;
  m.bandAdd = (e.mods & (ui::mod::kShift | ui::mod::kCtrl)) != 0;
  m.bandBase = m.selection;
}

bool CircuitCanvas::bandDrawn() const noexcept { return impl_->mode == Impl::DragMode::Band && impl_->tracker.moved; }
void CircuitCanvas::rebaseBand() {
  if (impl_->mode == Impl::DragMode::Band) impl_->bandBase = impl_->selection;
}

bool CircuitCanvas::onPointer(const ui::PointerEvent& e) {
  Impl& m = *impl_;
  const float us = m.uiScale();
  if (m.facesDoneFor != &e && facePointer(e)) return true;  // TMM.4 (BR.U: once an event)
  switch (e.type) {
    case ui::PointerType::Wheel: {
      if (e.mods & ui::mod::kCtrl) {
        zoomAt(e.pos, std::pow(1.15, static_cast<double>(e.wheel.y)));
      } else {
        const float step = 48.0f * us;
        if (e.mods & ui::mod::kShift) panBy(e.wheel.y * step, 0.0f);
        else panBy(-e.wheel.x * step, e.wheel.y * step);
      }
      return true;
    }
    case ui::PointerType::Down: {
      if (e.button == ui::PointerButton::Middle) return false;  // BR.AJ: the tree's pan (panBegin)
      if (tree()) tree()->setFocus(this);
      m.tracker.begin(e);
      if (e.button == ui::PointerButton::Left && (e.mods & ui::mod::kAlt)) {
        m.mode = Impl::DragMode::Pan;
        m.panLast = e.pos;
        return true;
      }
      if (e.button != ui::PointerButton::Left) return false;
      const CanvasHit hit = hitTest(e.pos);
      if (e.clickCount >= 2 && hit.kind == CanvasHit::Kind::Node && m.scene && onOpen) {
        const Symbol sym = m.scene->specs[m.scene->nodes[hit.index].spec].symbol;
        if (sym == Symbol::Subcircuit || sym == Symbol::Filter) {
          m.mode = Impl::DragMode::None;
          onOpen(hit.index);
          return true;
        }
      }
      if (hit.kind == CanvasHit::Kind::None) {
        beginBand(e);
        if (!m.bandAdd) clearSelection();
        return true;
      }
      m.mode = Impl::DragMode::Click;
      uint32_t node = UINT32_MAX, wire = UINT32_MAX;
      if (hit.kind == CanvasHit::Kind::Node) node = hit.index;
      else if (hit.kind == CanvasHit::Kind::Pin) node = m.scene->pins[hit.index].node;
      else wire = hit.index;
      const bool toggle = (e.mods & ui::mod::kCtrl) != 0, add = (e.mods & ui::mod::kShift) != 0;
      if (toggle) {
        Selection s = m.selection;
        auto flip = [](std::vector<uint32_t>& v, uint32_t x) {
          auto it = std::lower_bound(v.begin(), v.end(), x);
          if (it != v.end() && *it == x) v.erase(it);
          else v.insert(it, x);
        };
        if (node != UINT32_MAX) flip(s.nodes, node);
        if (wire != UINT32_MAX) flip(s.wires, wire);
        m.selection = std::move(s);
        m.selectionChanged();
      } else {
        const uint32_t nodes[1] = {node}, wires[1] = {wire};
        select(node != UINT32_MAX ? std::span<const uint32_t>(nodes) : std::span<const uint32_t>(),
               wire != UINT32_MAX ? std::span<const uint32_t>(wires) : std::span<const uint32_t>(), add);
      }
      return true;
    }
    case ui::PointerType::Move: {
      if (m.mode == Impl::DragMode::Pan) {
        panBy(e.pos.x - m.panLast.x, e.pos.y - m.panLast.y);
        m.panLast = e.pos;
        return true;
      }
      if (m.mode == Impl::DragMode::Band) {
        const ui::IRect before = drag::rubberBand(m.tracker.press, m.tracker.last);
        m.tracker.move(e.pos, us);
        if (!m.tracker.moved) return true;
        // Select what the band touches (nodes) or contains (wires), live.
        const ui::IRect band = drag::rubberBand(m.tracker.press, m.tracker.last);
        const Point2 a = toWorld({static_cast<float>(band.x), static_cast<float>(band.y)});
        const Point2 b = toWorld({static_cast<float>(band.right()), static_cast<float>(band.bottom())});
        Selection s = m.bandAdd ? m.bandBase : Selection{};
        if (m.scene) {
          const Point2 at = toWorld(m.tracker.press);
          const double zoom = view().zoom;
          for (uint32_t v = 0; v < m.scene->nodes.size(); ++v) {
            const SceneNode& n = m.scene->nodes[v];
            if (n.minZoom > 0.0f && zoom < n.minZoom) continue;                                       // a sketch: not editable there
            if (at.x >= n.x && at.x <= n.x + n.w && at.y >= n.y && at.y <= n.y + n.h) continue;  // the box is inside it
            if (!n.hidden && n.x <= b.x && n.x + n.w >= a.x && n.y <= b.y && n.y + n.h >= a.y) s.nodes.push_back(v);
          }
          for (uint32_t w = 0; w < m.scene->wires.size(); ++w) {
            const SceneWire& sw = m.scene->wires[w];
            if (!sw.hidden && sw.x0 >= a.x && sw.x1 <= b.x && sw.y0 >= a.y && sw.y1 <= b.y) s.wires.push_back(w);
          }
        }
        for (auto* v : {&s.nodes, &s.wires}) {
          std::sort(v->begin(), v->end());
          v->erase(std::unique(v->begin(), v->end()), v->end());
        }
        if (s.nodes != m.selection.nodes || s.wires != m.selection.wires) {
          m.selection = std::move(s);
          m.selectionChanged();
        } else {
          markDirty();
        }
        (void)before;
        return true;
      }
      if (m.mode == Impl::DragMode::Click) {
        m.tracker.move(e.pos, us);
        return true;
      }
      const CanvasHit hit = hitTest(e.pos);
      // CB.1: the segment of an orthogonal cable under the pointer (lit when a drag there would move it).
      Impl::HoverSeg hs;
      if (hit.kind == CanvasHit::Kind::Wire)
        if (const CableSegment sgm = m.segmentOf(hit.index, toWorld(e.pos)); sgm.wire != UINT32_MAX) hs = {sgm.wire, sgm.seg, sgm.slot};
      if (!(hs == m.hoverSeg)) {
        m.hoverSeg = hs;
        markDirty();
      }
      if (!(hit == m.hover)) {
        m.hover = hit;
        markDirty();
        if (onHoverChanged) onHoverChanged(hit);
        infoChanged();  // the info view names the node, pin or wire now under the pointer
      }
      return false;
    }
    case ui::PointerType::Up: {
      const bool band = m.mode == Impl::DragMode::Band;
      m.mode = Impl::DragMode::None;
      m.tracker.end();
      if (band) markDirty();  // the rubber band goes
      return true;
    }
    case ui::PointerType::Leave:
      m.hoverSeg = {};
      if (m.hover.kind != CanvasHit::Kind::None) {
        m.hover = {};
        markDirty();
        if (onHoverChanged) onHoverChanged(m.hover);
      }
      return false;
  }
  return false;
}

bool CircuitCanvas::faceKey(const ui::KeyEvent& e) {
  Impl& m = *impl_;
  if (!m.facesShown || m.faceFocus < 0 || static_cast<size_t>(m.faceFocus) >= m.faces.size() || faceDragging()) return false;
  const bool used = m.faces[static_cast<size_t>(m.faceFocus)].face->onKey(e);
  m.syncTextInput();  // TX.panel-faces: a digit may have opened a panel control's type-in
  if (!used) return false;
  markDirty();
  return true;
}

bool CircuitCanvas::onLeftoverKey(const ui::KeyEvent& e) {
  Impl& m = *impl_;
  if (!m.facesShown || m.faceFocus < 0 || static_cast<size_t>(m.faceFocus) >= m.faces.size() || faceDragging()) return false;
  return m.faces[static_cast<size_t>(m.faceFocus)].face->onLeftoverKey(e);
}

bool CircuitCanvas::onKey(const ui::KeyEvent& e) {
  if (faceKey(e)) return true;  // TMM.7: the focused face first (a keyframe's Delete)
  if (!e.down) return false;
  const ui::Mods mods = e.mods & ui::mod::kChordMask;
  if (e.key == ui::key::kEscape && faceDragging()) {  // TMM.4: Esc undoes a face's drag
    onInteractionCancelled();
    return true;
  }
  const Vec2 centre{static_cast<float>(rect().x) + static_cast<float>(rect().w) * 0.5f,
                    static_cast<float>(rect().y) + static_cast<float>(rect().h) * 0.5f};
  if (mods == ui::mod::kNone && e.key == 'f') {
    fitAll();
    return true;
  }
  if (mods == ui::mod::kNone && (e.key == '=' || e.key == '+')) {
    zoomAt(centre, 1.25);
    return true;
  }
  if (mods == ui::mod::kNone && e.key == '-') {
    zoomAt(centre, 0.8);
    return true;
  }
  if (mods == ui::mod::kNone && e.key == ui::key::kEscape && (!impl_->selection.nodes.empty() || !impl_->selection.wires.empty())) {
    clearSelection();
    return true;
  }
  // SW.U4: the arrows walk the blocks, Enter gives the selected block's controls the keys.
  if (mods == ui::mod::kNone && impl_->mode == Impl::DragMode::None) {
    if (e.key == ui::key::kLeft) return selectNeighbour(-1, 0);
    if (e.key == ui::key::kRight) return selectNeighbour(1, 0);
    if (e.key == ui::key::kUp) return selectNeighbour(0, -1);
    if (e.key == ui::key::kDown) return selectNeighbour(0, 1);
    if (e.key == ui::key::kReturn && impl_->selection.nodes.size() == 1) return focusFaceControls(impl_->selection.nodes.front());
  }
  return false;
}

bool CircuitCanvas::selectNeighbour(int dx, int dy) {
  Impl& m = *impl_;
  if (!m.scene) return false;
  const CircuitScene& sc = *m.scene;
  const double zoom = view().zoom;
  auto usable = [&](uint32_t i) {
    const SceneNode& n = sc.nodes[i];
    return !n.hidden && n.w > 0.0f && n.h > 0.0f && (n.minZoom <= 0.0f || zoom >= n.minZoom);
  };
  auto centre = [&](uint32_t i) { return Point2{sc.nodes[i].x + sc.nodes[i].w * 0.5f, sc.nodes[i].y + sc.nodes[i].h * 0.5f}; };
  const Vec2 mid{static_cast<float>(rect().x) + static_cast<float>(rect().w) * 0.5f, static_cast<float>(rect().y) + static_cast<float>(rect().h) * 0.5f};
  uint32_t from = UINT32_MAX;
  if (m.selection.nodes.size() == 1 && m.selection.nodes.front() < sc.nodes.size()) from = m.selection.nodes.front();
  uint32_t best = UINT32_MAX;
  double bestScore = std::numeric_limits<double>::infinity();
  const Point2 o = from != UINT32_MAX ? centre(from) : toWorld(mid);
  for (uint32_t i = 0; i < sc.nodes.size(); ++i) {
    if (i == from || !usable(i)) continue;
    const Point2 c = centre(i);
    const double ax = c.x - o.x, ay = c.y - o.y;
    double score = 0.0;
    if (from == UINT32_MAX) {
      score = std::hypot(ax, ay);  // nothing selected: the block nearest the view's centre
    } else {
      const double ahead = ax * dx + ay * dy, across = std::abs(ax * dy - ay * dx);
      if (ahead <= 0.5) continue;
      score = ahead + 2.0 * across;
    }
    if (score < bestScore) bestScore = score, best = i;
  }
  if (best == UINT32_MAX) return from != UINT32_MAX;  // (at the edge: the key is still the canvas's)
  const uint32_t pick = best;
  select(std::span<const uint32_t>(&pick, 1), {});
  const SceneNode& n = sc.nodes[best];
  const Vec2 a = toDevice({n.x, n.y}), b = toDevice({n.x + n.w, n.y + n.h});
  const ui::IRect r = rect();
  if (a.x < static_cast<float>(r.x) || a.y < static_cast<float>(r.y) || b.x > static_cast<float>(r.right()) || b.y > static_cast<float>(r.bottom())) {
    const Point2 at = toWorld(mid), c = centre(best);
    View v = view();
    v.x += c.x - at.x;
    v.y += c.y - at.y;
    setView(v);
  }
  if (tree() != nullptr) tree()->setFocus(this, true);
  markDirty();
  return true;
}

bool CircuitCanvas::focusFaceControls(uint32_t node) {
  Impl& m = *impl_;
  if (!m.facesShown || node >= m.faceOf.size() || m.faceOf[node] < 0) return false;
  const int32_t i = m.faceOf[node];
  if (m.faceFocus >= 0 && m.faceFocus != i) {
    const int32_t before = m.faceFocus;
    m.faceFocus = -1;
    m.blurFace(before);
  }
  if (m.ensureFace(static_cast<size_t>(i)) == nullptr || !m.faces[static_cast<size_t>(i)].face->focusControl(false, true)) return false;
  m.faceFocus = i;
  if (tree() != nullptr) tree()->setFocus(this, true);
  m.syncTextInput();
  markDirty();
  return true;
}

std::optional<Vec2> CircuitCanvas::contextMenuPoint() const {
  const Impl& m = *impl_;
  if (!m.scene || m.selection.nodes.size() != 1 || m.selection.nodes.front() >= m.scene->nodes.size()) return std::nullopt;
  const SceneNode& n = m.scene->nodes[m.selection.nodes.front()];
  const Vec2 p = toDevice({n.x + n.w * 0.5f, n.y + std::min(4.0f, n.h * 0.5f)});
  return rect().contains(p) ? std::optional<Vec2>(p) : std::nullopt;
}

bool CircuitCanvas::holdsMoves() const noexcept {
  const Impl& m = *impl_;
  return m.faceCapture >= 0 && static_cast<size_t>(m.faceCapture) < m.faces.size() &&
         m.faces[static_cast<size_t>(m.faceCapture)].face->holdsMoves();
}

void CircuitCanvas::onCaptureLost() {
  Impl& m = *impl_;
  clearNodeDrag();  // TX.block-drag
  if (m.faceCapture >= 0 && static_cast<size_t>(m.faceCapture) < m.faces.size()) {  // TMM.4: the drag is undone
    m.faces[static_cast<size_t>(m.faceCapture)].face->cancelDrag();
    m.faceCapture = -1;
    markDirty();
  }
  if (m.mode == Impl::DragMode::Band) markDirty();
  m.mode = Impl::DragMode::None;
  m.tracker.end();
}

void CircuitCanvas::onInteractionCancelled() {
  Impl& m = *impl_;
  clearNodeDrag();  // TX.block-drag: a host's drag cancelled: the lifted nodes back in place
  if (m.faceCapture >= 0 && static_cast<size_t>(m.faceCapture) < m.faces.size()) {  // TMM.4
    m.faces[static_cast<size_t>(m.faceCapture)].face->cancelDrag();
    m.faceCapture = -1;
    markDirty();
  }
  if (m.mode == Impl::DragMode::Band) {  // the selection from before the band comes back
    m.selection = m.bandBase;
    m.selectionChanged();
  }
  m.mode = Impl::DragMode::None;
  m.tracker.end();
}

const CanvasHit& CircuitCanvas::hovered() const noexcept { return impl_->hover; }
bool CircuitCanvas::panning() const noexcept { return impl_->mode == Impl::DragMode::Pan; }

bool CircuitCanvas::panBegin(ui::Vec2) {
  if (tree()) tree()->setFocus(this);
  impl_->mode = Impl::DragMode::Pan;
  return true;
}

void CircuitCanvas::panBy(ui::Vec2 d) { panBy(d.x, d.y); }

void CircuitCanvas::panEnd() {
  if (impl_->mode == Impl::DragMode::Pan) impl_->mode = Impl::DragMode::None;
}

bool CircuitCanvas::altHeld() const noexcept { return tree() && (tree()->mods() & ui::mod::kAlt) != 0; }

ui::Cursor CircuitCanvas::cursorAt(ui::Vec2 pos) const {
  if (panning() || altHeld()) return ui::Cursor::Move;
  return faceCursor(pos);  // TMM.4 (Inherit elsewhere)
}

ui::InfoText CircuitCanvas::info() const {
  const Impl& m = *impl_;
  if (ui::InfoText t; faceInfo(t)) return t;  // TMM.4
  if (!m.scene || m.hover.kind == CanvasHit::Kind::None) return {"Circuit", "Ctrl+wheel zooms, the wheel scrolls, F fits the whole patch."};
  const CircuitScene& sc = *m.scene;
  m.infoBody.clear();
  if (m.hover.kind == CanvasHit::Kind::Wire) {
    const WireStyle& ws = sc.wires[m.hover.index].style;
    m.infoTitle = "Wire";
    m.infoBody = ws.boolean ? "bool" : "real";
    m.infoBody += ws.rate == WireRate::Const ? ", const" : (ws.rate == WireRate::Param ? ", param rate" : ", audio rate");
    if (ws.poly) m.infoBody += ", per voice";
    if (ws.lanes != 0) m.infoBody += ", " + std::to_string(ws.lanes) + (ws.lanesStereo ? " stereo lanes" : " lanes");  // FD.2, SL.2
    if (ws.modulation) m.infoBody += ", modulating a parameter";
    return {m.infoTitle, m.infoBody};
  }
  const uint32_t v = m.hover.kind == CanvasHit::Kind::Pin ? sc.pins[m.hover.index].node : m.hover.index;
  const SymbolSpec& spec = sc.specs[sc.nodes[v].spec];
  // Title: what the node is ("add", "parameter cutoff", "mix = lerp"); body: what it does, then the hovered pin.
  const bool atomLike = spec.symbol != Symbol::Subcircuit && spec.symbol != Symbol::Filter && spec.symbol != Symbol::Const &&
                        spec.symbol != Symbol::Param && spec.symbol != Symbol::Input && spec.symbol != Symbol::Output &&
                        spec.symbol != Symbol::Export && spec.symbol != Symbol::Unknown;
  const std::string what = atomLike && !spec.kind.empty() ? std::string(spec.kind)
                           : spec.title.empty()            ? std::string(spec.kind.empty() ? "node" : spec.kind)
                           : spec.kind.empty() || spec.kind == "subcircuit" || spec.kind == "constant"
                               ? spec.title
                               : std::string(spec.kind) + " " + spec.title;
  m.infoTitle = spec.caption.empty() ? what : spec.caption + " = " + what;
  if (spec.symbol == Symbol::Subcircuit || spec.symbol == Symbol::Filter)
    m.infoBody = "Subcircuit " + spec.title + ". Double-click to open it.";
  else if (spec.symbol == Symbol::Const)
    m.infoBody = "Constant: a fixed value.";
  else
    m.infoBody = std::string(spec.help);
  if (m.hover.kind == CanvasHit::Kind::Pin) {
    const ScenePin& pin = sc.pins[m.hover.index];
    if (!m.infoBody.empty()) m.infoBody += " ";
    m.infoBody += std::string(pin.input ? "Input " : "Output ") +
                  (pin.label != UINT32_MAX ? sc.strings[pin.label] : std::to_string(pin.port)) + ".";
  }
  return {m.infoTitle, m.infoBody};
}

// ---- TMM.4: faces --------------------------------------------------------------------------------------------------

void CircuitCanvas::rebindFaces() {
  impl_->bindFaces(true);
  impl_->pollFaces();
  markDirty();
}

Face* CircuitCanvas::hostedFace(uint32_t node) const noexcept {
  const Impl& m = *impl_;
  return node < m.faceOf.size() && m.faceOf[node] >= 0 ? m.ensureFace(static_cast<size_t>(m.faceOf[node])) : nullptr;
}
MetaFace* CircuitCanvas::faceOn(uint32_t node) const noexcept {
  const Impl& m = *impl_;
  if (node >= m.faceOf.size() || m.faceOf[node] < 0 || m.faces[static_cast<size_t>(m.faceOf[node])].panel) return nullptr;
  return static_cast<MetaFace*>(hostedFace(node));
}
Face* CircuitCanvas::madeFaceOn(uint32_t node) const noexcept {
  const Impl& m = *impl_;
  return node < m.faceOf.size() && m.faceOf[node] >= 0 ? m.faces[static_cast<size_t>(m.faceOf[node])].face.get() : nullptr;
}
MetaFace* CircuitCanvas::madeFaceAt(size_t i) const noexcept { return impl_->faces[impl_->metaIdx[i]].meta(); }
Face* CircuitCanvas::madePanelAt(size_t i) const noexcept { return impl_->faces[impl_->panelIdx[i]].face.get(); }
void CircuitCanvas::setEagerFaces(size_t n, size_t kept) {
  impl_->eagerFaces = n;
  impl_->facesKept = kept;
}
bool CircuitCanvas::sparse() const noexcept { return impl_->sparse; }
size_t CircuitCanvas::facesMade() const noexcept {
  size_t n = 0;
  for (const auto& h : impl_->faces) n += h.face ? 1 : 0;
  return n;
}
bool CircuitCanvas::focusFaceText(uint32_t node, uint32_t element) {
  Impl& m = *impl_;
  if (node >= m.faceOf.size() || m.faceOf[node] < 0) return false;
  const int32_t i = m.faceOf[node];
  if (m.faceFocus >= 0 && m.faceFocus != i) {
    const int32_t before = m.faceFocus;
    m.faceFocus = -1;
    m.blurFace(before);
  }
  if (m.ensureFace(static_cast<size_t>(i)) == nullptr || !m.faces[static_cast<size_t>(i)].face->focusText(element)) return false;
  m.faceFocus = i;
  if (tree() != nullptr) tree()->setFocus(this);
  m.syncTextInput();
  markDirty();
  return true;
}
size_t CircuitCanvas::faceCount() const noexcept { return impl_->metaIdx.size(); }
// (sparse, and the maker has no face for it after all: no such scene comes from a host that asks — the project patch's
// makers make every face its scene lists)
MetaFace& CircuitCanvas::faceAt(size_t i) const noexcept { return *static_cast<MetaFace*>(impl_->ensureFace(impl_->metaIdx[i])); }
uint32_t CircuitCanvas::faceNode(size_t i) const noexcept { return impl_->faces[impl_->metaIdx[i]].node; }
// TX.panel-faces
size_t CircuitCanvas::panelCount() const noexcept { return impl_->panelIdx.size(); }
Face& CircuitCanvas::panelAt(size_t i) const noexcept { return *impl_->ensureFace(impl_->panelIdx[i]); }
uint32_t CircuitCanvas::panelNode(size_t i) const noexcept { return impl_->faces[impl_->panelIdx[i]].node; }
Face* CircuitCanvas::panelOn(uint32_t node) const noexcept {
  const Impl& m = *impl_;
  if (node >= m.faceOf.size() || m.faceOf[node] < 0) return nullptr;
  return m.faces[static_cast<size_t>(m.faceOf[node])].panel ? hostedFace(node) : nullptr;
}
std::optional<ui::Vec2> CircuitCanvas::faceLocal(uint32_t node, ui::Vec2 pos) const noexcept {
  const Impl& m = *impl_;
  if (node >= m.faceOf.size() || m.faceOf[node] < 0) return std::nullopt;
  return m.localOf(m.faces[static_cast<size_t>(m.faceOf[node])], toWorld(pos));
}
bool CircuitCanvas::faceVisible(uint32_t node) const noexcept {
  const Impl& m = *impl_;
  return m.facesShown && m.scene && node < m.faceOf.size() && m.faceOf[node] >= 0 &&
         m.faceVisible(m.faces[static_cast<size_t>(m.faceOf[node])]);
}
void CircuitCanvas::damageFace(uint32_t node, const ui::Rect* local) {  // TL.6
  Impl& m = *impl_;
  ui::UiTree* tr = tree();
  if (tr == nullptr || !faceVisible(node)) return;
  const auto& h = m.faces[static_cast<size_t>(m.faceOf[node])];
  if (local == nullptr) return m.damageFace(h);
  SceneNode n = m.scene->nodes[h.node];
  n.x += m.shiftOf(h.node).x, n.y += m.shiftOf(h.node).y;  // TX.block-drag
  const float k = h.scale;
  const ui::IRect cr = m.shownRect();
  const ui::Rect d{std::max(m.devX(n.x + local->x0 * k) - 2.0f, static_cast<float>(cr.x)),
                   std::max(m.devY(n.y + local->y0 * k) - 2.0f, static_cast<float>(cr.y)),
                   std::min(m.devX(n.x + local->x1 * k) + 2.0f, static_cast<float>(cr.right())),
                   std::min(m.devY(n.y + local->y1 * k) + 2.0f, static_cast<float>(cr.bottom()))};
  if (d.x1 > d.x0 && d.y1 > d.y0) tr->damage().add(d);
}
void CircuitCanvas::followControls() {
  if (impl_->scene && impl_->lod() != Lod::Far) impl_->followControls(nullptr);
}
void CircuitCanvas::wakeFaces() { impl_->pollFaces(); }
bool CircuitCanvas::animatingFaces() const noexcept { return impl_->faceTimer != 0; }
void CircuitCanvas::setFacesShown(bool on) {
  Impl& m = *impl_;
  if (m.facesShown == on) return;
  m.facesShown = on;
  if (!on) m.hideFaces();
  m.chunks.clear();  // the Far chunks hold face nodes as boxes when faces are off
  m.chunkScale = 0.0f;
  markDirty();
}
bool CircuitCanvas::facesShown() const noexcept { return impl_->facesShown; }
void CircuitCanvas::hideFaces() { impl_->hideFaces(); }
bool CircuitCanvas::faceDragging() const noexcept { return impl_->faceCapture >= 0; }

// ---- TX.cables -------------------------------------------------------------------------------------------------------

void CircuitCanvas::setBare(bool on) {
  if (std::exchange(impl_->noGround, on) != on) markDirty();
}

void CircuitCanvas::setCablesAnimated(bool on) {
  Impl& m = *impl_;
  if (m.sim.animated() == on) return;
  const bool wasAwake = m.sim.awake();
  m.sim.setAnimated(on);
  m.orbitAnimated = on;  // TX.orbit-ports: the ports' slides too
  if (!on && m.orbitsMoving()) {
    for (Impl::OrbitRef& o : m.orbits) o.cur = o.target;
    m.refreshOrbitCables();
    markDirty();
    m.pinsMoved();
  }
  if (wasAwake) markDirty();
}
bool CircuitCanvas::cablesAnimated() const noexcept { return impl_->sim.animated(); }

graph::Point2 CircuitCanvas::pinPoint(uint32_t pin) const noexcept {
  const Impl& m = *impl_;
  if (!m.scene || pin >= m.scene->pins.size()) return {};
  return m.pinXY(pin);
}
bool CircuitCanvas::pinOrbits(uint32_t pin) const noexcept { return impl_->orbitAt(pin) >= 0; }
float CircuitCanvas::portAngle(uint32_t pin) const noexcept {
  const int32_t o = impl_->orbitAt(pin);
  return o >= 0 ? impl_->orbits[static_cast<size_t>(o)].cur : 0.0f;
}
float CircuitCanvas::portTarget(uint32_t pin) const noexcept {
  const int32_t o = impl_->orbitAt(pin);
  return o >= 0 ? impl_->orbits[static_cast<size_t>(o)].target : 0.0f;
}
bool CircuitCanvas::portsMoving() const noexcept { return impl_->orbitsMoving(); }
uint64_t CircuitCanvas::portSolves() const noexcept { return impl_->orbitSolves; }

void CircuitCanvas::setPortAngle(uint32_t pin, float angle) {
  Impl& m = *impl_;
  const int32_t oi = m.orbitAt(pin);
  if (oi < 0) return;
  Impl::OrbitRef& o = m.orbits[static_cast<size_t>(oi)];
  o.held = true;
  o.heldAngle = wrapAngle(angle);
  const uint32_t one[1] = {o.node};
  m.retarget(one);
  m.damagePort(o);
  o.cur = o.target;  // the held port is where the pointer puts it (the other one slides out of its way)
  m.damagePort(o);
  m.refreshOrbitCables();
  markDirty();
  m.pinsMoved();
}

void CircuitCanvas::releasePort(uint32_t pin) {
  Impl& m = *impl_;
  const int32_t oi = m.orbitAt(pin);
  if (oi < 0 || !m.orbits[static_cast<size_t>(oi)].held) return;
  m.orbits[static_cast<size_t>(oi)].held = false;
  const uint32_t one[1] = {m.orbits[static_cast<size_t>(oi)].node};
  m.retarget(one);
  m.refreshOrbitCables();
  markDirty();
}

bool CircuitCanvas::cablesMoving() const noexcept { return impl_->sim.awake(); }

std::span<const graph::Point2> CircuitCanvas::cablePoints(uint32_t wire) const noexcept {
  const Impl& m = *impl_;
  if (wire >= m.cableOf.size() || m.cableOf[wire] < 0) return {};
  return m.sim.points(static_cast<uint32_t>(m.cableOf[wire]));
}

void CircuitCanvas::cablesThrough(float x0, float y0, float x1, float y1, std::vector<uint32_t>& out) const {
  const Impl& m = *impl_;
  for (uint32_t i = 0; i < m.cables.size(); ++i) {
    const CableSim::Box& b = m.sim.bounds(i);
    if (b.x1 < x0 || b.x0 > x1 || b.y1 < y0 || b.y0 > y1 || m.inert(m.cables[i].fromNode) || m.inert(m.cables[i].toNode)) continue;
    const std::span<const Point2> p = m.sim.points(i);
    for (size_t j = 0; j + 1 < p.size(); ++j) {
      // The part of the segment inside the rect (Liang–Barsky): none, or it passes through.
      const float dx = p[j + 1].x - p[j].x, dy = p[j + 1].y - p[j].y;
      float t0 = 0.0f, t1 = 1.0f;
      auto clip = [&](float d, float lo, float hi) {  // lo ≤ d·t ≤ hi
        if (d == 0.0f) return lo <= 0.0f && hi >= 0.0f;
        const float a = lo / d, c = hi / d;
        t0 = std::max(t0, std::min(a, c)), t1 = std::min(t1, std::max(a, c));
        return t0 <= t1;
      };
      if (!clip(dx, x0 - p[j].x, x1 - p[j].x) || !clip(dy, y0 - p[j].y, y1 - p[j].y)) continue;
      out.push_back(m.cables[i].wire);
      break;
    }
  }
}

graph::Point2 CircuitCanvas::cableMidpoint(uint32_t wire) const noexcept {
  const std::span<const graph::Point2> p = cablePoints(wire);
  if (p.empty()) return {};
  // The point halfway along the rope.
  float total = 0.0f;
  for (size_t i = 0; i + 1 < p.size(); ++i) total += std::hypot(p[i + 1].x - p[i].x, p[i + 1].y - p[i].y);
  float rest = 0.5f * total;
  for (size_t i = 0; i + 1 < p.size(); ++i) {
    const float l = std::hypot(p[i + 1].x - p[i].x, p[i + 1].y - p[i].y);
    if (l >= rest && l > 0.0f) return {p[i].x + (p[i + 1].x - p[i].x) * rest / l, p[i].y + (p[i + 1].y - p[i].y) * rest / l};
    rest -= l;
  }
  return p.back();
}

// ---- CB.1: orthogonal cables ----
CircuitCanvas::CableSegment CircuitCanvas::cableSegmentAt(ui::Vec2 d) const {
  const Impl& m = *impl_;
  if (!m.scene || m.cables.empty() || m.lod() == Lod::Far || !rect().contains(d)) return {};
  const CanvasHit hit = hitTest(d);
  if (hit.kind != CanvasHit::Kind::Wire) return {};
  return m.segmentOf(hit.index, toWorld(d));
}

const OrthoPath* CircuitCanvas::cablePath(uint32_t wire) const noexcept {
  const Impl& m = *impl_;
  if (wire >= m.cableOf.size() || m.cableOf[wire] < 0) return nullptr;
  const auto i = static_cast<uint32_t>(m.cableOf[wire]);
  return m.cables[i].ortho ? &m.sim.orthoPathOf(i) : nullptr;
}

OrthoRoute CircuitCanvas::cableLanes(uint32_t wire) const noexcept {
  const Impl& m = *impl_;
  if (wire >= m.cableOf.size() || m.cableOf[wire] < 0 || static_cast<size_t>(m.cableOf[wire]) >= m.orthoLane.size()) return {};
  return m.orthoLane[static_cast<size_t>(m.cableOf[wire])];
}

uint64_t CircuitCanvas::cablePlaces() const noexcept { return impl_->sim.orthoPlaces(); }
uint64_t CircuitCanvas::cableLanePasses() const noexcept { return impl_->lanePasses; }
CircuitCanvas::CableSegment CircuitCanvas::hoveredCableSegment() const noexcept {
  const Impl& m = *impl_;
  CableSegment sgm;
  if (m.hoverSeg.wire == UINT32_MAX) return sgm;
  sgm.wire = m.hoverSeg.wire, sgm.seg = m.hoverSeg.seg, sgm.slot = m.hoverSeg.slot;
  if (const OrthoPath* path = cablePath(sgm.wire); path != nullptr && sgm.slot != kOrthoNone) sgm.vertical = path->free[sgm.slot].vertical;
  return sgm;
}

bool CircuitCanvas::beginCableRoute(uint32_t wire, uint8_t slot) {
  Impl& m = *impl_;
  if (m.routeDrag.on || wire >= m.cableOf.size() || m.cableOf[wire] < 0 || slot >= kOrthoSlots) return false;
  const auto i = static_cast<uint32_t>(m.cableOf[wire]);
  if (!m.cables[i].ortho) return false;
  const OrthoPath& path = m.sim.orthoPathOf(i);
  if (path.free[slot].seg == kOrthoNone) return false;
  Impl::RouteDrag& rd = m.routeDrag;
  rd.snaps.clear();
  rd.vertical = path.free[slot].vertical;
  // Where it snaps: its own automatic place, and a lane either side of every other segment running the same way — where
  // those sit WITHOUT this cable (a bundle it is leaving closes up behind it: the lanes beside what remains).
  rd.snaps.push_back(path.free[slot].base);
  const float own = (m.sim.orthoEnds(i).wide ? kOrthoLaneWide : kOrthoLane) * m.sim.orthoEnds(i).scale;
  m.laneSkip = i;
  m.relane();
  m.laneSkip = UINT32_MAX;
  for (uint32_t j = 0; j < m.cables.size(); ++j) {
    if (j == i || !m.cables[j].ortho) continue;
    const OrthoPath other = orthoPath(m.orthoNow(m.cables[j]), m.orthoOffsets(j));
    const float gap = 0.5f * (own + (m.sim.orthoEnds(j).wide ? kOrthoLaneWide : kOrthoLane) * m.sim.orthoEnds(j).scale);
    for (uint8_t k = 0; k < kOrthoSlots; ++k)
      if (other.free[k].seg != kOrthoNone && other.free[k].vertical == rd.vertical) {
        rd.snaps.push_back(other.free[k].pos - gap);
        rd.snaps.push_back(other.free[k].pos + gap);
      }
  }
  rd.on = true;
  rd.cable = i;
  rd.slot = slot;
  // The dragged segment starts where it is drawn (its lane becomes its own offset: nothing jumps under the pointer).
  m.orthoManual[i].off[slot] = (path.free[slot].pos - path.free[slot].base) / std::max(m.sim.orthoEnds(i).scale, kOrthoMinScale);
  m.relane();
  m.placeOrthos();
  markDirty();
  return true;
}

void CircuitCanvas::dragCableRoute(float world, bool snap) {
  Impl& m = *impl_;
  Impl::RouteDrag& rd = m.routeDrag;
  if (!rd.on || rd.cable >= m.cables.size()) return;
  const OrthoPath& path = m.sim.orthoPathOf(rd.cable);
  const OrthoPath::Free& fr = path.free[rd.slot];
  if (fr.seg == kOrthoNone) return;  // (its shape changed under the drag: nothing to move)
  float at = world;
  if (snap) {
    const float reach = kCableSnapPx * m.uiScale() / std::max(m.s(), 1e-30f);
    float best = reach;
    for (const float q : rd.snaps)
      if (std::fabs(q - world) <= best) best = std::fabs(q - world), at = q;
  }
  at = std::clamp(at, fr.lo, fr.hi);
  const float off = (at - fr.base) / std::max(m.sim.orthoEnds(rd.cable).scale, kOrthoMinScale);
  if (off == m.orthoManual[rd.cable].off[rd.slot]) return;
  m.orthoManual[rd.cable].off[rd.slot] = off;
  m.relane();
  m.placeOrthos();
}

std::vector<CircuitCanvas::CableRouted> CircuitCanvas::endCableRoute() {
  Impl& m = *impl_;
  std::vector<CableRouted> out;
  Impl::RouteDrag& rd = m.routeDrag;
  if (!rd.on) return out;
  // The dragged cable's offset, and those of the segments that made room for it (their lanes become their own
  // offsets: the bundle stays as it was arranged, whatever joins it later).
  for (uint32_t i = 0; i < m.cables.size(); ++i) {
    if (!m.cables[i].ortho) continue;
    bool changed = i == rd.cable;
    OrthoRoute r = m.orthoManual[i];
    if (i != rd.cable)
      for (const OrthoLaneScratch::Item& it : m.laneScratch.pinnedGroup)
        if (it.cable < m.laneCable.size() && m.laneCable[it.cable] == i) {
          r.off[it.slot] += m.orthoLane[i].off[it.slot];
          changed = true;
        }
    if (!changed) continue;
    out.push_back({m.cables[i].wire, r});
    m.orthoManual[i] = r;
  }
  rd.on = false;
  m.relane();
  m.placeOrthos();
  markDirty();
  return out;
}

void CircuitCanvas::cancelCableRoute() {
  Impl& m = *impl_;
  if (m.scene == nullptr) return;
  m.routeDrag.on = false;
  for (uint32_t i = 0; i < m.cables.size(); ++i)
    if (m.cables[i].ortho) m.orthoManual[i] = m.scene->wires[m.cables[i].wire].route;
  m.relane();
  m.placeOrthos();
  markDirty();
}

bool CircuitCanvas::routingCable() const noexcept { return impl_->routeDrag.on; }

void CircuitCanvas::setLooseCable(graph::Point2 from, graph::Point2 to, const WireStyle& style, bool snapped, uint32_t slot) {
  Impl& m = *impl_;
  if (slot >= kLooseSlots) return;
  Impl::Loose& l = m.loose[slot];
  if (!l.on || l.dropped) {
    if (l.on) m.clearLoose(l);
    l.sim.setCarry(kLooseCableCarry);
    l.sim.setAnimated(m.sim.animated());
    const CableSim::Spec sp{1, from, from};  // it comes out of the port
    l.sim.sync({&sp, 1});
    l.on = true;
    l.base = m.simKeys;
    std::sort(l.base.begin(), l.base.end());
  }
  if (l.snap != snapped || !(l.style == style)) markDirty();
  l.snap = snapped;
  l.style = style;
  l.sim.setEnds(0, from, to, true);
  m.damageLoose(l);
  if (l.sim.awake()) {
    if (l.last < 0.0 && tree() != nullptr) l.last = tree()->now();
    requestFrame();
  }
}

void CircuitCanvas::dropLooseCable(uint32_t slot) {
  Impl& m = *impl_;
  if (slot >= kLooseSlots || !m.loose[slot].on) return;
  if (slot > 0) {  // bug-wire-cut: the scene as it is now (its connection made) takes its motion over
    m.adoptLoose(m.loose[slot]);
    if (!m.loose[slot].on) return;
  }
  m.loose[slot].dropped = true;
  m.loose[slot].snap = false;
  requestFrame();  // it goes at the next frame unless a new cable took its motion over first
}

void CircuitCanvas::clearLooseCable() {
  for (Impl::Loose& l : impl_->loose) impl_->clearLoose(l);
}
void CircuitCanvas::clearLooseCable(uint32_t slot) {
  if (slot < kLooseSlots) impl_->clearLoose(impl_->loose[slot]);
}
bool CircuitCanvas::looseCable(uint32_t slot) const noexcept { return slot < kLooseSlots && impl_->loose[slot].on; }
bool CircuitCanvas::looseCableSnapped(uint32_t slot) const noexcept {
  return slot < kLooseSlots && impl_->loose[slot].on && impl_->loose[slot].snap;
}
bool CircuitCanvas::looseCableMoving(uint32_t slot) const noexcept {
  return slot < kLooseSlots && impl_->loose[slot].on && impl_->loose[slot].sim.awake();
}
std::span<const graph::Point2> CircuitCanvas::looseCablePoints(uint32_t slot) const noexcept {
  if (slot >= kLooseSlots) return {};
  const Impl::Loose& l = impl_->loose[slot];
  return l.on && l.sim.size() > 0 ? l.sim.points(0) : std::span<const graph::Point2>{};
}

std::optional<graph::Point2> CircuitCanvas::faceControlPoint(uint32_t node, std::string_view param, graph::Point2 toward) const {
  const Impl& m = *impl_;
  if (!m.scene || node >= m.scene->nodes.size() || !m.faced(node)) return std::nullopt;
  const auto& h = m.faces[static_cast<size_t>(m.faceOf[node])];
  if (hostedFace(node) == nullptr) return std::nullopt;
  const std::optional<ControlAnchor> an = h.face->controlAnchor(param);
  if (!an) return std::nullopt;
  const SceneNode& n = m.scene->nodes[node];
  const Point2 centre{n.x + an->at.x * h.scale, n.y + an->at.y * h.scale};
  const float dx = toward.x - centre.x, dy = toward.y - centre.y, len = std::sqrt(dx * dx + dy * dy);
  const float r = an->radius * h.scale;
  return len > r + 1e-3f ? Point2{centre.x + dx / len * r, centre.y + dy / len * r} : centre;
}

void CircuitCanvas::setNodeDrag(std::span<const uint32_t> nodes, graph::Point2 offset) {
  Impl& m = *impl_;
  if (!m.scene) return;
  // The same set (each move of a drag): only the offset — no allocation, no scan.
  const bool same = nodes.size() == m.dragNodes.size() && std::is_sorted(nodes.begin(), nodes.end()) &&
                    std::equal(nodes.begin(), nodes.end(), m.dragNodes.begin());
  if (same && offset == m.dragOffset) return;
  if (!same) {
    m.dragNodes.assign(nodes.begin(), nodes.end());
    std::sort(m.dragNodes.begin(), m.dragNodes.end());
    m.dragNodes.erase(std::unique(m.dragNodes.begin(), m.dragNodes.end()), m.dragNodes.end());
    std::erase_if(m.dragNodes, [&](uint32_t v) { return v >= m.scene->nodes.size(); });
    if (m.dragNodes.empty()) m.shiftNodes.clear(), m.shiftLayer.clear(), m.shiftOffsets.clear();
    m.buildLift();
    m.buildOrbitLive();  // TX.orbit-ports
  }
  m.dragOffset = offset;
  if (!m.anyLift()) m.clearLift();
  // TX.orbit-ports: the ports on the moved blocks and on their cables' other ends turn toward where those are now.
  m.retarget(m.orbitLive);
  m.refreshCableEnds(true);
  markDirty();
}

void CircuitCanvas::setNodeShift(std::span<const uint32_t> nodes, std::span<const uint8_t> layers,
                                 std::span<const graph::Point2> offsets) {
  Impl& m = *impl_;
  if (!m.scene || layers.size() != nodes.size()) return;
  // The same sets (each move of a drag): only the offsets — no allocation, no scan of the scene.
  const bool same = nodes.size() == m.shiftNodes.size() && offsets.size() == m.shiftOffsets.size() &&
                    std::equal(nodes.begin(), nodes.end(), m.shiftNodes.begin()) &&
                    std::equal(layers.begin(), layers.end(), m.shiftLayer.begin());
  if (same && std::equal(offsets.begin(), offsets.end(), m.shiftOffsets.begin())) return;
  if (!same) {
    m.shiftNodes.clear();
    m.shiftLayer.clear();
    for (size_t i = 0; i < nodes.size(); ++i)
      if (nodes[i] < m.scene->nodes.size() && layers[i] < offsets.size() &&
          !std::binary_search(m.dragNodes.begin(), m.dragNodes.end(), nodes[i]))
        m.shiftNodes.push_back(nodes[i]), m.shiftLayer.push_back(layers[i]);
    m.shiftOffsets.assign(offsets.begin(), offsets.end());
    m.buildLift();
    m.buildOrbitLive();
  } else {
    std::copy(offsets.begin(), offsets.end(), m.shiftOffsets.begin());
  }
  if (!m.anyLift()) m.clearLift();
  m.retarget(m.orbitLive);
  m.refreshCableEnds(true);
  markDirty();
}

void CircuitCanvas::clearNodeDrag() {
  Impl& m = *impl_;
  if (!m.anyLift()) return;
  m.clearLift();
  // TX.orbit-ports: back to where the scene settles them.
  thread_local std::vector<uint32_t> live;
  live.swap(m.orbitLive);
  m.orbitLive.clear();
  m.retarget(live);
  m.refreshCableEnds(true);
  markDirty();
}

void CircuitCanvas::setDragCopies(bool on) {
  Impl& m = *impl_;
  if (m.dragCopies == on || m.dragNodes.empty()) return;
  m.dragCopies = on;
  m.buildLift();
  // The ports on them and on their cables' other ends turn back to where the blocks stand, or after them again.
  thread_local std::vector<uint32_t> live;
  live = m.orbitLive;
  m.buildOrbitLive();
  m.retarget(on ? live : m.orbitLive);
  m.refreshCableEnds(true);
  markDirty();
}
bool CircuitCanvas::dragCopies() const noexcept { return impl_->dragCopies; }

std::span<const uint32_t> CircuitCanvas::draggedNodes() const noexcept { return impl_->dragNodes; }
graph::Point2 CircuitCanvas::nodeDragOffset() const noexcept { return impl_->dragOffset; }
bool CircuitCanvas::lifting() const noexcept { return impl_->paintPass >= 1; }
std::span<const uint32_t> CircuitCanvas::shiftedNodes() const noexcept { return impl_->shiftNodes; }
graph::Point2 CircuitCanvas::nodeOffset(uint32_t node) const noexcept { return impl_->shiftOf(node); }
uint8_t CircuitCanvas::nodeLayer(uint32_t node) const noexcept { return impl_->layerOf(node); }
uint8_t CircuitCanvas::paintLayer() const noexcept { return static_cast<uint8_t>(std::max<int8_t>(impl_->paintPass, 0)); }

void CircuitCanvas::wakeCables() {
  Impl& m = *impl_;
  if (m.glowTimer != 0 || m.cables.empty() || !cableLevels) return;  // polling already, or nothing to light
  m.pollCables();
}

float CircuitCanvas::cableGlow(uint32_t wire) const noexcept {
  const Impl& m = *impl_;
  if (wire >= m.cableOf.size() || m.cableOf[wire] < 0) return 0.0f;
  return m.cables[static_cast<size_t>(m.cableOf[wire])].glowShown;
}
bool CircuitCanvas::cableGlowPolling() const noexcept { return impl_->glowTimer != 0; }

void CircuitCanvas::finishWheelRun() {
  Impl& m = *impl_;
  if (m.faceWheel >= 0 && static_cast<size_t>(m.faceWheel) < m.faces.size()) m.faces[static_cast<size_t>(m.faceWheel)].face->endWheel();
  m.faceWheel = -1;
}

bool CircuitCanvas::facePointer(const ui::PointerEvent& e) {
  Impl& m = *impl_;
  if (!m.facesShown || m.faces.empty() || !m.scene) return false;
  using K = FacePointer::Kind;
  if (e.type != ui::PointerType::Wheel && m.faceWheel >= 0) {  // a wheel run ends at the next other event
    if (static_cast<size_t>(m.faceWheel) < m.faces.size()) m.faces[static_cast<size_t>(m.faceWheel)].face->endWheel();
    m.faceWheel = -1;
  }
  switch (e.type) {
    case ui::PointerType::Down: {
      // MX.24: a middle press (the pan) is no press of a face: the key focus stays (a type-in stays open while the
      // view moves under it).
      if (e.button == ui::PointerButton::Middle) return false;
      // Any press moves the key focus; a face's control takes it below (TX.panel-faces: the old face's type-in commits).
      const int32_t before = m.faceFocus;
      m.faceFocus = -1;
      // MX.3: a popup the face opens on the press (the Math op's radial menu) takes the key focus: keep it there.
      const ui::Widget* focus0 = tree() ? tree()->focus() : nullptr;
      // Left presses, and right presses a face uses (TMM.9: resetting harmonic bars); Alt+Left pans.
      bool taken = false;
      Face* fp0 = nullptr;
      // MD.1: an Alt+press a face claims (a knob's depth arc: Alt+click toggles its polarity) is the face's too.
      // BR23.A: and so is any Alt+press on what has its own meaning for Alt (Face::ownsAlt: a plugin's editor).
      const int32_t under = (e.mods & ui::mod::kAlt) ? m.faceUnder(e.pos) : -1;
      const FacePointer ap = under >= 0 ? m.pointerOf(under, e, K::Down) : FacePointer{};
      const bool altFace = under >= 0 && (m.faces[static_cast<size_t>(under)].face->ownsAlt(ap.local) ||
                                          (e.button == ui::PointerButton::Left && m.faces[static_cast<size_t>(under)].face->altPress(ap.local, ap.pxPerUnit)));
      if ((e.button == ui::PointerButton::Left || e.button == ui::PointerButton::Right) && (!(e.mods & ui::mod::kAlt) || altFace)) {
        // TX.cables: a press on a cable's plug is the cable's, not the control's under it.
        // TX.orbit-ports: a floating panel is over the cables too.
        // MD.4: and a control's modulation ring (a thin band round the control the plug sits on: on a small control the
        // plug covered all of it); the plug's middle, off the ring, still picks the cable up. BR21.D: but a left press on
        // a param control (Face::paramAt) is the control's, plug or not: a modulated control stays a control (a plug on a
        // slider's thumb took the press, and the block was dragged instead).
        if (const int32_t i = m.faceUnder(e.pos);
            i >= 0 && (m.popupUnder(e.pos) >= 0 || m.cableEndAt(e.pos) == UINT32_MAX || faceDepthAt(e.pos) ||
                       (e.button == ui::PointerButton::Left && m.onFaceParam(e.pos)))) {
          Face& f = *m.faces[static_cast<size_t>(i)].face;
          const FacePointer fp = m.pointerOf(i, e, K::Down);
          if (before >= 0 && before != i) m.blurFace(before);
          if (f.hitTest(fp.local, fp.pxPerUnit) >= 0 && f.onPointer(fp)) {
            taken = true;
            fp0 = &f;
          }
        }
      }
      if (!taken) {
        m.blurFace(before);
        m.syncTextInput();
        return false;
      }
      if (tree() && (tree()->focus() == focus0 || tree()->focus() == nullptr)) tree()->setFocus(this);
      // The face's edit may have rebuilt the scene (TMM.7): find it again (it lives on, kept or retired).
      const int32_t now = m.indexOf(fp0);
      m.faceFocus = now;
      m.faceCapture = now >= 0 && fp0->dragging() ? now : -1;
      m.syncTextInput();
      markDirty();
      return true;
    }
    case ui::PointerType::Move: {
      if (m.faceCapture >= 0) {
        (void)m.faces[static_cast<size_t>(m.faceCapture)].face->onPointer(m.pointerOf(m.faceCapture, e, K::Move));
        markDirty();
        return true;
      }
      const int32_t i = m.faceUnder(e.pos);
      if (m.faceHover >= 0 && m.faceHover != i && static_cast<size_t>(m.faceHover) < m.faces.size() &&
          m.faces[static_cast<size_t>(m.faceHover)].face->setHoveredPart(Face::kNone))
        markDirty();
      if (m.faceHover != i) infoChanged();
      m.faceHover = i;
      if (i >= 0) {
        Face& f = *m.faces[static_cast<size_t>(i)].face;
        const FacePointer fp = m.pointerOf(i, e, K::Move);
        ++m.stats.faceHoverMoves;
        if (f.setHoveredPart(f.hitTest(fp.local, fp.pxPerUnit))) {
          markDirty();
          infoChanged();  // the face's info names the control under the pointer
        }
        if (f.onPointer(fp)) {  // TMM.9: the face's own hover (a bar, a draw cursor, Alt)
          markDirty();
          infoChanged();
        }
      }
      return false;
    }
    case ui::PointerType::Up: {
      if (m.faceCapture < 0) return false;
      const int32_t i = m.faceCapture;
      m.faceCapture = -1;
      Face* f = m.faces[static_cast<size_t>(i)].face.get();
      (void)f->onPointer(m.pointerOf(i, e, K::Up));
      // TX.panel-faces: a panel's control may take the keys after its press (a number box's type-in).
      m.faceFocus = m.indexOf(f);
      m.syncTextInput();
      markDirty();
      return true;
    }
    case ui::PointerType::Wheel: {
      const int32_t i = m.faceUnder(e.pos);
      if (m.faceWheel >= 0 && m.faceWheel != i && static_cast<size_t>(m.faceWheel) < m.faces.size())
        m.faces[static_cast<size_t>(m.faceWheel)].face->endWheel();
      if (ui::UiTree* t = tree(); t && t->wheelRun() != this) t->finishWheelRun();  // SW-A-03: another run ends first
      const bool used = i >= 0 && m.faces[static_cast<size_t>(i)].face->onPointer(m.pointerOf(i, e, K::Wheel));
      m.faceWheel = used ? i : -1;
      if (used && tree() != nullptr) tree()->setWheelRun(this);  // the next press or key ends it
      // CB.1: a wheel a face used may have changed only its own view state (the Sampler editor's zoom: no document
      // change, so no rebuild repaints it): the face is drawn again. (It used to be repainted only by whatever else
      // was animating — a rope still swinging after the block grew; a still canvas showed the old picture.)
      if (used) damageFace(m.faces[static_cast<size_t>(i)].node, nullptr);
      return used;
    }
    case ui::PointerType::Leave: {
      if (m.faceHover >= 0 && static_cast<size_t>(m.faceHover) < m.faces.size() &&
          m.faces[static_cast<size_t>(m.faceHover)].face->setHoveredPart(Face::kNone))
        markDirty();
      m.faceHover = -1;
      return false;
    }
  }
  return false;
}

bool CircuitCanvas::onText(const ui::TextEvent& e) {
  Impl& m = *impl_;
  if (!m.facesShown || m.faceFocus < 0 || static_cast<size_t>(m.faceFocus) >= m.faces.size()) return false;
  Face& f = *m.faces[static_cast<size_t>(m.faceFocus)].face;
  const bool used = f.onText(e);
  m.syncTextInput();
  if (used) markDirty();
  return used;
}

ui::Cursor CircuitCanvas::faceCursor(ui::Vec2 pos) const {
  const Impl& m = *impl_;
  if (m.faceCapture >= 0) {
    const Face& f = *m.faces[static_cast<size_t>(m.faceCapture)].face;
    return f.cursor(f.hoveredPart() >= 0 ? f.hoveredPart() : 0);
  }
  const int32_t i = m.faceUnder(pos);
  if (i < 0) return ui::Cursor::Inherit;
  const auto& h = m.faces[static_cast<size_t>(i)];
  const Face& f = *h.face;
  return f.cursor(f.hitTest(m.localOf(h, toWorld(pos)), m.s() * h.scale));
}

bool CircuitCanvas::faceTakes(ui::Vec2 pos) const { return impl_->faceCapture >= 0 || impl_->faceUnder(pos) >= 0; }

bool CircuitCanvas::faceDepthAt(ui::Vec2 pos) const {  // MD.3
  const Impl& m = *impl_;
  if (!m.facesShown) return false;
  const int32_t i = m.faceUnder(pos);
  if (i < 0) return false;
  const auto& h = m.faces[static_cast<size_t>(i)];
  return h.face->altPress(m.localOf(h, toWorld(pos)), m.s() * h.scale);
}

CircuitCanvas::FaceParamHit CircuitCanvas::faceParamAt(ui::Vec2 pos) const {
  const Impl& m = *impl_;
  FaceParamHit out;
  const int32_t i = m.faceUnder(pos);
  if (i < 0) return out;
  const auto& h = m.faces[static_cast<size_t>(i)];
  out.node = h.node;
  out.param = h.face->paramAt(m.localOf(h, toWorld(pos)));
  return out;
}

bool CircuitCanvas::faceInfo(ui::InfoText& out) const {
  const Impl& m = *impl_;
  const int32_t i = m.faceCapture >= 0 ? m.faceCapture : m.faceHover;
  if (i < 0 || static_cast<size_t>(i) >= m.faces.size()) return false;
  const Face& f = *m.faces[static_cast<size_t>(i)].face;
  if (f.hoveredPart() == Face::kNone) return false;
  f.describe(f.hoveredPart(), m.faceTitle, m.faceBody);
  if (m.faceTitle.empty() && m.faceBody.empty()) return false;
  out = {m.faceTitle, m.faceBody};
  return true;
}

}  // namespace pq::views::circuit
