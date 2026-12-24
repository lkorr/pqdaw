// VS.0: what the terrain's shaders share (pq/ui/terrain.h; renderer_terrain.cpp fills it). Ported from PQ Meter's
// modules/waterfall_gl.cpp.
//
// Descriptors: 0 levels (dB: x = point, y = slot), 1 palette ([frequency][level]) or the picture (VS.10), 2 the view, 3 the rows.

const int N = 512;  // ui::kTerrainCols

layout(set = 0, binding = 2, std140) uniform View {
  vec4 R0, R1, R2;  // the rotation's rows, acting on (F, H, T); w: with a picture, the box' lengths along F, H, T
  vec4 xf;          // sx, sy, cx, cy (target px, y down)
  vec4 size;        // target w, h (px), perspective, height
  vec4 level;       // floor dB, 1 / range, gamma, time fade; with a picture (VS.10): how much its dark parts are brightened, how see-through its low ones are
  vec4 look;        // shading, emissive, the end faces' alpha, the lines' alpha
  vec4 line;        // the segment quads' half width, the body's, the core's, the line width (px)
  vec4 glow;        // the halo layers' alphas (widest first), the oldest age that has one
  vec4 line2;       // the core's brightening: offset, slope; VS.10: where the front wall stands: T, its row
  // VS.10 (ui::TerrainPicture):
  vec4 pic0;        // its rows, its lines, the rows at the low and the high edge
  vec4 pic1;        // bend, bend Hz, row 0's Hz, octaves
  vec4 pic2;        // how dark outside the lit patch, the rules' alpha, the bar lines', how many rows the terrain has
  vec4 ground;      // under it; w: 1 when there is a picture
  vec4 rules[4];    // the picture's rows with a rule (< 0: none)
  vec4 pic3;        // how much a coated part takes on its colour; 1 / its rows, 1 / (its lines + 2); how much of the slopes' colour there is
  vec4 tints[10];   // the coats' colours
  // VS.17 (ui::TerrainPicture::Field): what lies on it:
  vec4 field;       // how strong it is (0: there is none), 1: a veil (else a line at a half), the line's px, its dash (bars)
  vec4 above, below;  // its colours; above.w: the line of the levels where the slots' second ones begin
  // VS.25 (ui::TerrainSheet):
  vec4 sheet0;      // the height of 0 dB, of a dB, how far from 0 dB that holds (H), how strong all of it is (0: there is none)
  vec4 sheet1;      // the surface far from flat, how much more of it where it is seen edge-on, 1 / the dB on the way there; its fade behind the front wall
  vec4 sheet2;      // the lines along time, flat and far from it; those across it
  vec4 sheet3;      // how much there is of the lines across it that lie halfway, the curtains, how dark the ground under it is, a line's px
  vec4 sheet4;      // 1 / the rows from line to line along time, how many across it to a bar, its edges
  vec4 sheetAbove, sheetBelow;  // its colours; w: T of its two ends
  vec4 sheetFlat;   // … ; its fade before the front wall
  vec4 sheet5;      // the room for what goes further, up, down; z: how far from the slots' levels to their second ones (TerrainPicture::second); w: how far
                    // a picture steps back (… ::back)
} u;
// How far from flat it looks (0 … 1): a dB or two are told from none, while the height stays even.
float muchOf(float db) { return 1.0 - exp(-pow(abs(db) * u.sheet1.z, 0.75)); }
// … of what covers a surface, whatever that way is: under 1 dB next to nothing, there the lines alone say it.
float hazeOf(float db) { return muchOf(db) * smoothstep(0.3, 2.2, abs(db)); }
bool pictured() { return u.ground.w != 0.0; }
// VS.10: how strong a point of a pictured strip is by its level: low parts are see-through; and how much is taken off that (hundreds
// of rows less than 3 of 255 strong: their rounding would add up to a tint).
float seen(float level) { return mix(1.0, smoothstep(0.1, 0.9, level), u.level.y); }
float taken() { return 0.012 * u.level.y; }

layout(push_constant) uniform Push {
  int mode;  // surface: 0 strips with side walls, 1 the end face of row `row`; curves: 0 a row's, 1 those of the front wall, 2 what lies under them
  int flip;  // columns from the far side to the near one run high to low
  int row;   // the first row
} pc;
