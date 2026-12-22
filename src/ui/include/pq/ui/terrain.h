#pragma once

// VS.0: a height field drawn on the GPU into a texture (the Waterfall's terrain; ported from PQ Meter's
// modules/waterfall_gl.cpp, OpenGL → this renderer).
//
// The heights live in a texture, one row of kCols levels (dB) per time slice, uploaded once per slice (2 KB); the mesh is
// made in the vertex shader (shaders/terrain.vert: a triangle strip per pair of rows, drawn instanced), and colour and
// light are evaluated per pixel (shaders/terrain.frag). Curves (the leading edge, the wireframe) are antialiased strokes
// (shaders/terrain_line.*). It is drawn into a multisampled colour + DEPTH target the renderer owns and shares among all
// terrains, resolved into the terrain's own texture (premultiplied alpha, top row first), which a draw list then places
// with BlendMode::Premultiplied: so it works wherever a widget paints, in any number of instances, in the window and in
// the offscreen renderer alike.
//
// Order and depth. Rows are given back to front (painter's order) and blend over each other, so a faded slice shows what
// is behind it. Every surface fragment also writes its depth (compare ALWAYS: under painter's order the last one written
// is the nearest), so geometry drawn after the terrain in the same pass — VS.7's threshold planes — can be depth-tested
// against it. Clip z is linear in the view depth and shares the vertices' w: a large quad and the terrain's small
// triangles agree under perspective too (project() in terrain_common.glsl is the one projection).
//
// Terrain is the face's handle: it owns the textures through the TexturePool and renders only when something changed
// (new levels, another palette, rows, view or line): an unchanged frame records nothing. UI thread only.

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "pq/ui/color.h"
#include "pq/ui/draw_list.h"

namespace pq::ui {

class TexturePool;

inline constexpr uint32_t kTerrainCols = 512;                 // points a slice
inline constexpr uint32_t kTerrainSlots = 320;                // the ring of slices
inline constexpr uint32_t kTerrainLiveSlot = kTerrainSlots;   // one more: the live leading edge
inline constexpr uint32_t kTerrainMaxRows = kTerrainSlots + 4;
inline constexpr uint32_t kTerrainPalette = 64;               // the palette is kTerrainPalette²: [frequency][level]

// One cross-section, in painter's order. Its levels are a blend of two slots (a row can sit between slices); refA … the
// row behind it (its slope along time), invDT 1 / (T − that row's T). T: +1 the newest … −1 the oldest.
struct TerrainRow {
  float slotA = 0.0f, slotB = 0.0f, mix = 0.0f, T = 0.0f;
  float refA = 0.0f, refB = 0.0f, refMix = 0.0f, invDT = 0.0f;
  bool operator==(const TerrainRow&) const = default;
};
// The curves: the leading edge of a solid terrain, every row of a wireframe. Widths in px.
struct TerrainLine {
  float halfPx = 0.0f, corePx = 0.0f;      // half widths of the body and the bright core (0: not drawn)
  float bright0 = 0.0f, bright1 = 0.0f;    // the core: the colour toward white by b0 + b1 · level
  float glow[3] = {0.0f, 0.0f, 0.0f};      // the halo layers' alphas, widest first (all 0: none)
  float widthPx = 1.0f;                    // the line width the halo scales from
  float glowMaxAge = 1.0f;                 // the halo only on rows younger than this (0 … 1)
  bool operator==(const TerrainLine&) const = default;
};
// The box (F, H, T): frequency across, height up, time in depth; x = cx + (R₀·q) / w · sx, y = cy − (R₁·q) / w · sy,
// w = max(0.35, 1 − perspK · R₂·q) (cam3d::Projector), px of the target, y down.
struct TerrainView {
  float R[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  float sx = 1.0f, sy = 1.0f, cx = 0.0f, cy = 0.0f, perspK = 0.0f;
  float floorDb = -78.0f, invRange = 1.0f / 78.0f, gamma = 1.0f;  // level = clamp((dB − floor) · invRange) ^ gamma
  float height = 1.0f;     // H runs ± height
  float shading = 1.0f, emissive = 1.0f, timeFade = 0.0f;
  float edgeFade = 1.0f;   // the end faces and the leading edge (0 seen edge-on, where the painter's order flips)
  bool solid = true;       // false: the rows' curves alone
  bool newestLast = true;  // the rows run oldest to newest
  bool operator==(const TerrainView&) const = default;
};

// What Renderer::queueTerrain draws: `rows` of `levels` (kTerrainCols wide) in `palette`'s colours into the top-left w × h
// texels of `out`. (VS.7's planes and VS.9's second row set are further members here and further draws in the pass.)
struct TerrainPass {
  TextureId out = 0, levels = 0, palette = 0;
  uint32_t w = 0, h = 0;
  std::span<const TerrainRow> rows;
  TerrainView view;
  TerrainLine line;
};

class Terrain {
public:
  Terrain() = default;
  ~Terrain();
  Terrain(const Terrain&) = delete;
  Terrain& operator=(const Terrain&) = delete;

  // Uses `pool` from now on (null or detached: none). True: the textures are new — upload every slice and the palette.
  bool attach(TexturePool* pool);
  bool attached() const noexcept;
  void release();  // gives the textures back (a hidden face)

  // Levels (dB) of the consecutive slots [slot, slot + levels.size() / kTerrainCols).
  void setLevels(uint32_t slot, std::span<const float> levels);
  void setPalette(std::span<const Rgba> colours);  // kTerrainPalette² entries
  // The terrain seen by `view` in a w × h px target, in `rows` (≤ kTerrainMaxRows). False: nothing to draw.
  bool render(uint32_t w, uint32_t h, std::span<const TerrainRow> rows, const TerrainView& view, const TerrainLine& line);
  // Places the last render with its top-left corner at (x, y) device px, texel for pixel, its alpha times `alpha`.
  void draw(DrawList& dl, float x, float y, uint32_t alpha = 255) const;

  // Tests: passes asked for so far, slices uploaded.
  uint64_t renders() const noexcept { return renders_; }
  uint64_t slicesUploaded() const noexcept { return slices_; }

private:
  std::shared_ptr<TexturePool> pool_;
  TextureId levels_ = 0, palette_ = 0, out_ = 0;
  uint32_t outW_ = 0, outH_ = 0, w_ = 0, h_ = 0;
  bool dirty_ = true;
  std::vector<TerrainRow> rows_;
  TerrainView view_;
  TerrainLine line_;
  uint64_t renders_ = 0, slices_ = 0;
};

}  // namespace pq::ui
