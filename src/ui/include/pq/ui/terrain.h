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
// VS.10: coloured from a PICTURE (TerrainPicture) instead of the palette. The picture is a texture whose lines are moments and
// whose texels across are rows of frequency (views/src/visualizer/print_picture.h); seen from straight above without
// perspective or light the terrain is that picture, pixel for pixel, whatever its heights. Such a terrain
//   has a FRONT row, the last one or one in the middle: its wall and the curves that stand in it are drawn there, and what lies
//   before it over them;
//   places its columns by the picture's rows, evenly or along the EQ display's frequency axis or in between (`bend`);
//   carries frequency rules and bar lines on its surface, a lit patch, and coats of colour (marks beside each slot's levels);
//   can have two heights everywhere (setSecond) and is drawn anywhere between them: on the way from one to the other nothing is uploaded;
//   writes no depth (nothing asks for it);
//   seen straight from the front, where its strips lie over each other by the dozen, is drawn into its own texture with one sample a
//   pixel, its edges smoothed by the shader (terrain_front.vert): the same picture for a third of the GPU's time.
//
// Terrain is the face's handle: it owns the textures through the TexturePool and renders only when something changed
// (new levels, another palette, rows, view or line): an unchanged frame records nothing. UI thread only.

#include <algorithm>
#include <cmath>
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
// The slot of the n-th of a row of lines without end.
constexpr uint32_t terrainSlotOf(int64_t n) noexcept { return static_cast<uint32_t>((n % kTerrainSlots + kTerrainSlots) % kTerrainSlots); }
inline constexpr uint32_t kTerrainMoreRows = 192;            // … and these where the rows' time jumps: three at the same T for each jump
inline constexpr uint32_t kTerrainMaxCurves = 24;             // VS.10: curves in the front wall
inline constexpr uint32_t kTerrainRules = 16;
inline constexpr uint32_t kTerrainTints = 10;                 // VS.10: colours a slice's parts can be coated with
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
  // With a picture (VS.22): what 1 is along F, H, T (q is their product), and w goes by the depth without H's part: 1 − perspK · (R₆ F + R₈ T).
  float len[3] = {1.0f, 1.0f, 1.0f};
  float floorDb = -78.0f, invRange = 1.0f / 78.0f, gamma = 1.0f;  // level = clamp((dB − floor) · invRange) ^ gamma
  float height = 1.0f;     // H runs ± height
  float shading = 1.0f, emissive = 1.0f, timeFade = 0.0f;
  float edgeFade = 1.0f;   // the end faces and the leading edge (0 seen edge-on, where the painter's order flips)
  bool solid = true;       // false: the rows' curves alone
  bool newestLast = true;  // the rows run oldest to newest
  bool operator==(const TerrainView&) const = default;
};

// VS.10: what a picture's terrain knows of a row beside its levels.
struct TerrainRowLook {
  float column = 0.0f;  // the picture's line it lies on (line n's middle is n + 0.5; may run past `lines`: it wraps)
  float rise = 1.0f;    // its heights times this
  float alpha = 1.0f;
  float bar = 0.0f;     // which bar it is at: a line is drawn wherever this passes a whole number
  // The picture's lines [from, to) are the ones its part of the terrain is coloured from: `column` is among them, and a pixel that spans
  // several lines sees none beside them. (There lies what is shown elsewhere, or was some time ago.)
  float from = -1e9f, to = 1e9f;
  float spare[2] = {};
  bool operator==(const TerrainRowLook&) const = default;
};
// VS.10: what a slot says beside its rows, in the texels after them, spread evenly over all rows: whether that part is in the lit
// patch, how strongly (0 … 1) it is coated with which of TerrainPicture::tints, and (VS.17) how much of TerrainPicture::Field is there,
// −1 … 1; `broken`: its line has dashes.
inline float terrainMark(bool lit, float strength, uint32_t tint, float field = 0.0f, bool broken = false) noexcept {
  const auto s = static_cast<uint32_t>(std::clamp(strength, 0.0f, 1.0f) * 255.0f + 0.5f), f = static_cast<uint32_t>(std::lround(std::clamp(field, -1.0f, 1.0f) * 511.0f)) & 1023u;
  return static_cast<float>((lit ? 1u : 0u) + 2u * (s + 256u * (tint % kTerrainTints + 16u * (f + (broken ? 1024u : 0u)))));  // (whole numbers below 2^24: exact)
}
// VS.30: a level of a slot with the colour its slope has (RGB8; 0: none) where its picture is darker than it is high: in the whole part, 4 bits
// a channel, the level behind the point, to 1 / 4096. (≤ 1: a level alone.)
inline float terrainSlope(float level, uint32_t rgb) noexcept {
  const auto four = [&](int shift) { return ((rgb >> shift & 255u) * 15u + 127u) / 255u; };
  const uint32_t c = four(0) + 16u * (four(8) + 16u * four(16));
  return c < 2 ? level : static_cast<float>(c) + std::min(level, 4095.0f / 4096.0f);
}
// VS.51: a second level (Terrain::setSecond), and how see-through it is: as one of `as` would be (0 … 1, to 1 / 255), whatever tilts the heights. In
// the whole part, the level behind the point. (< 2: a level alone, as see-through as it is high.)
inline float terrainThin(float level, float as) noexcept {
  return static_cast<float>(2 + static_cast<int>(std::clamp(as, 0.0f, 1.0f) * 255.0f + 0.5f)) + std::clamp(level, 0.0f, 4095.0f / 4096.0f);
}
// A colour (0 … 1) in such a cell of a curve's slot (TerrainCurve::kCells).
inline float terrainColour(float r, float g, float b) noexcept {
  const auto byte = [](float v) { return static_cast<uint32_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
  return static_cast<float>(byte(r) + 256u * (byte(g) + 256u * byte(b)));
}
// A curve in the front wall: the levels of `slot`. The rest of the slot, where another one has its marks, says how strong the
// curve is along its rows; where its level is 0 there is none.
struct TerrainCurve {
  float slot = 0.0f, halfPx = 0.75f, glow = 0.0f;  // half its width; the alpha of a halo around it
  float fill = 0.0f;                               // the alpha of its colour under it, at the curve; none is left at the floor
  float r = 1.0f, g = 1.0f, b = 1.0f, a = 1.0f;
  float to = -1.0f;                                // the fill ends at this slot's curve instead, where it is the strongest
  // Where it has which colour, and how strong it is: this slot's coats say it. Below 0 it has its own, and is as strong as the
  // cells after its slot's rows say (plain numbers of 0 … 1, no marks: kOwn), or there where the marks there say lit (kOwnLit).
  // kCells: its colour changes along its rows, the cells after them say it (terrainColour).
  static constexpr float kOwn = -1.0f, kOwnLit = -2.0f, kCells = -3.0f;
  float coat = kOwn;
  bool operator==(const TerrainCurve&) const = default;
};
struct TerrainPicture {
  TextureId texture = 0;          // 0: none, the palette colours the terrain
  float lines = 1.0f;             // of its ring: line n is texture line 1 + n mod `lines` of lines + 2 (the ends hold their neighbours)
  float rows = 1.0f;              // across. A slot's levels are its first `rows` texels (≤ kTerrainCols), its marks (terrainMark) the rest of it
  float row0 = 0.0f, row1 = 1.0f; // the rows at the low and the high edge
  float hz0 = 20.0f, octaves = 1.0f;  // row r is hz0 · 2^(octaves · r / rows)
  float bend = 0.0f, bendHz = 10.0f;  // 0: rows lie evenly; 1: by log(1 + Hz / bendHz)
  float ground[3] = {0.0f, 0.0f, 0.0f};  // under what is transparent in it
  float lift = 0.0f;              // how much its dark parts are brightened (0: not): the height says how loud it is, the colour whose it is
  float thin = 0.0f;              // how see-through its low parts are (terrainThin): seen along the ground, all rows end at the least there ever was
  // VS.30: how much what is darker than it is high is filled up with the colour of the cell its height comes from (terrainSlope), and how much
  // softer its light is.
  float risen = 0.0f;
  float second = 0.0f;            // how far its heights are from the slots' levels to their second ones (Terrain::setSecond; 1: these alone)
  float back = 0.0f;              // how far it steps back behind the front wall: so much of its colour is the ground's, the rest is greyer; not its coat
  float lit = 0.0f;               // how much darker everything outside the lit patch is (0: there is none)
  float ruleAlpha = 0.0f, barAlpha = 0.0f, wallAlpha = 1.0f;
  float tint = 0.0f;              // how much a coated part takes on its colour (0: not at all)
  struct Tint {
    float r = 0.0f, g = 0.0f, b = 0.0f;
    bool operator==(const Tint&) const = default;
  } tints[kTerrainTints];
  // VS.17: what the slots' field is drawn as, in one colour where it is above 0 and in another one below: a line where it passes a half, or
  // a veil as strong as it is, more of it on the slopes that face the viewer.
  struct Field {
    float alpha = 0.0f;   // 0: nothing
    bool veil = false;
    float widthPx = 1.25f, dash = 0.02f;  // the line's; a broken one's dashes and gaps together, bars
    Tint above, below;
    bool operator==(const Field&) const = default;
  } field;
  float rules[kTerrainRules] = {};  // rows with a rule (below 0: none)
  uint32_t front = 0;             // the row the wall and the curves stand at
  bool through = false;           // the curves are seen through what lies before that row
  bool operator==(const TerrainPicture&) const = default;
};

// VS.25: a second, see-through surface over a picture's terrain, on the same rows: `heights` holds dB, a line for each slot, a texel for
// each of the picture's rows. It is flat at `at` where they are 0. Drawn after the terrain, which it always lies above.
struct TerrainSheet {
  TextureId heights = 0;             // 0: none
  // H of 0 dB, H a dB, as far as H `even` from there; what goes further gets closer together, all of it in `over` (up) and `under` (down, > 0).
  float at = 0.0f, perDb = 0.0f, even = 1.0f, over = 1.0f, under = 1.0f;
  float alpha = 1.0f;                // of all of it
  // It fades with the rows below it (TerrainRowLook::alpha), to these powers: behind the front wall, and before it.
  float behind = 1.0f, before = 1.0f;
  // How strong each part of it is where it is flat and where it is far from flat (`fullDb`: 63 % of the way there).
  struct Part {
    float flat = 0.0f, full = 0.0f;
    bool operator==(const Part&) const = default;
  };
  float fullDb = 4.0f;
  Part along, across, border;  // lines along time, across it, its edges
  float fill = 0.0f;           // the surface, far from flat; from 2 dB down there is less of it, and none where it is flat: a haze over all that
  float rim = 0.0f;            // … ; more of it where it is seen edge-on
  float curtain = 0.0f;        // under the lines across it, down (or up) to 0 dB
  float shade = 0.0f;          // how dark the ground is under the surface
  float widthPx = 1.0f;
  float rowsPerLine = 19.2f;   // between two lines along time
  // The lines across it, by TerrainRowLook::bar: how many to one of it; how much there is of those halfway.
  float linesPerBar = 1.0f, halves = 0.0f;
  TerrainPicture::Tint above, below, flat;
  bool operator==(const TerrainSheet&) const = default;
};

// What Renderer::queueTerrain draws: `rows` of `levels` (kTerrainCols wide) in `palette`'s colours into the top-left w × h
// texels of `out`. (VS.7's planes and VS.9's second row set are further members here and further draws in the pass.)
struct TerrainPass {
  TextureId out = 0, levels = 0, palette = 0;
  uint32_t second = 0;  // the line of `levels` where the slots' second ones begin (0: there are none)
  uint32_t w = 0, h = 0;
  std::span<const TerrainRow> rows;
  TerrainView view;
  TerrainLine line;
  TerrainPicture picture{};
  TerrainSheet sheet{};                     // with a picture
  std::span<const TerrainRow> ribs{};       // its curtains, back to front; TerrainRow::invDT: the number of the row each comes after
  std::span<const TerrainRowLook> looks{};  // with a picture: one a row
  std::span<const TerrainCurve> curves{};   // ≤ kTerrainMaxCurves
};

class Terrain {
public:
  Terrain() = default;
  ~Terrain();
  Terrain(const Terrain&) = delete;
  Terrain& operator=(const Terrain&) = delete;

  // Uses `pool` from now on (null or detached: none). True: the textures are new — upload every slice and the palette.
  // `more`: slots after the live one (VS.10: the front wall's curves). `second`: with room for setSecond().
  bool attach(TexturePool* pool, uint32_t more = 0, bool second = false);
  bool attached() const noexcept;
  void release();  // gives the textures back (a hidden face)

  // Levels (dB) of the consecutive slots [slot, slot + levels.size() / kTerrainCols). (With a picture: 0 … 1 for a view whose floor
  // is 0 and range 1, the marks after them.)
  void setLevels(uint32_t slot, std::span<const float> levels);
  // The second levels (0 … 1) of slots before the live one, `cols` each: with a picture they can be as high as that instead, or anything between
  // (TerrainPicture::second), and as see-through as terrainThin says. What is live, and the curves, have one height.
  void setSecond(uint32_t slot, std::span<const float> levels, uint32_t cols);
  void setPalette(std::span<const Rgba> colours);  // kTerrainPalette² entries
  // The terrain seen by `view` in a w × h px target, in `rows` (≤ kTerrainMaxRows + kTerrainMoreRows). False: nothing to draw.
  bool render(uint32_t w, uint32_t h, std::span<const TerrainRow> rows, const TerrainView& view, const TerrainLine& line);
  // VS.10: coloured from `picture`, which somebody else owns; `looks`: one a row. After it changed inside: pictureChanged().
  bool render(uint32_t w, uint32_t h, std::span<const TerrainRow> rows, const TerrainView& view, const TerrainPicture& picture,
              std::span<const TerrainRowLook> looks, std::span<const TerrainCurve> curves, const TerrainSheet& sheet = {}, std::span<const TerrainRow> ribs = {});
  // VS.25: the texture a sheet's heights are in, `cols` a line (0: it is given back). True: it is new, and flat.
  bool attachSheet(uint32_t cols);
  TextureId sheet() const noexcept { return sheet_; }
  void setSheet(uint32_t slot, std::span<const float> db);
  void pictureChanged() noexcept { dirty_ = true; }
  // Places the last render with its top-left corner at (x, y) device px, texel for pixel, its alpha times `alpha`.
  void draw(DrawList& dl, float x, float y, uint32_t alpha = 255) const;

  // Tests: passes asked for so far, slices uploaded.
  uint64_t renders() const noexcept { return renders_; }
  uint64_t slicesUploaded() const noexcept { return slices_; }  // (one with a second height is one)
  uint64_t sheetsUploaded() const noexcept { return sheets_; }  // lines of the sheet
  const TerrainPicture& picture() const noexcept { return picture_; }  // as it was drawn last

private:
  bool renderPass(uint32_t w, uint32_t h, const TerrainPass& scene);
  std::shared_ptr<TexturePool> pool_;
  uint32_t slots_ = 0, second_ = 0;  // second_: TerrainPass::second
  TextureId levels_ = 0, palette_ = 0, out_ = 0, sheet_ = 0;
  uint32_t sheetCols_ = 0;
  uint32_t outW_ = 0, outH_ = 0, w_ = 0, h_ = 0;
  bool dirty_ = true;
  std::vector<TerrainRow> rows_;
  TerrainView view_;
  TerrainLine line_;
  TerrainPicture picture_;
  std::vector<TerrainRowLook> looks_;
  std::vector<TerrainCurve> curves_;
  TerrainSheet sheetLook_;
  std::vector<TerrainRow> ribs_;
  uint64_t renders_ = 0, slices_ = 0, sheets_ = 0;
};

}  // namespace pq::ui
