// VS.0: what the terrain's shaders share (pq/ui/terrain.h; renderer_terrain.cpp fills it). Ported from PQ Meter's
// modules/waterfall_gl.cpp.
//
// Descriptors: 0 levels (dB: x = point, y = slot), 1 palette ([frequency][level]), 2 the view, 3 the rows.

const int N = 512;  // ui::kTerrainCols

layout(set = 0, binding = 2, std140) uniform View {
  vec4 R0, R1, R2;  // the rotation's rows, acting on (F, H, T)
  vec4 xf;          // sx, sy, cx, cy (target px, y down)
  vec4 size;        // target w, h (px), perspective, height
  vec4 level;       // floor dB, 1 / range, gamma, time fade
  vec4 look;        // shading, emissive, the end faces' alpha, the lines' alpha
  vec4 line;        // the segment quads' half width, the body's, the core's, the line width (px)
  vec4 glow;        // the halo layers' alphas (widest first), the oldest age that has one
  vec4 line2;       // the core's brightening: offset, slope
} u;

layout(push_constant) uniform Push {
  int mode;  // surface: 0 strips with side walls, 1 the end face of row `row`
  int flip;  // columns from the far side to the near one run high to low
  int row;   // the first row
} pc;
