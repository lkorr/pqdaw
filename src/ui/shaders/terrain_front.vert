#version 450
#extension GL_GOOGLE_include_directive : require
// VS.10: a strip of a pictured terrain seen straight from the front (ui::Renderer draws it so when a row's depth moves nothing on the
// screen). What terrain.vert and terrain.frag make of it from there, but for one sample a pixel: hundreds of strips lie over each other,
// dozens on every pixel, and blending each into four samples was nearly all the GPU did. So the strip is drawn a pixel larger than it is,
// and the fragment stage works out how much of the pixel lies between its two rows.
// One instance (a triangle strip of 2 N vertices) a strip, between rows `row` + instance and the next.
#include "terrain_common.glsl"
#include "terrain_vertex.glsl"

layout(location = 0) out vec3 vAt;             // height (0 the floor .. 1), the picture's row; the row its colour is read at (as rowLevel)
layout(location = 1) out vec2 vHeight;         // of the two rows there
layout(location = 2) out vec2 vAlpha;          // (may be below 0)
layout(location = 3) out vec2 vLit;
layout(location = 4) out vec4 vCoat0;          // the coats' colours times their strengths, their strengths
layout(location = 5) out vec4 vCoat1;
layout(location = 6) flat out vec4 vColumn;    // the picture's: the first row's, from there to the second's; the least height that is a pixel, 1 / a pixel's width in rows of the picture
layout(location = 7) flat out vec3 vEdge;      // 1 / how much the distance to either row changes over a pixel; the only rule that can be near
// (Flat: of the first point of a triangle, so of the point before the pixel.)

void main() {
  int c = gl_VertexIndex / 2, c0 = max(c - 1, 0), c1 = min(c + 1, N - 1), first = pc.row + gl_InstanceIndex;
  vec4 r0 = rows[2 * first], r1 = rows[2 * first + 2], l0 = lookOf(first), l1 = lookOf(first + 1);
  float at = rowAt(float(c)), F = acrossAt(float(c));
  vec2 rise = vec2(l0.y, l1.y), level0 = rowLevelAt(r0.xyz, at), level1 = rowLevelAt(r1.xyz, at);
  vHeight = vec2(level0.x, level1.x) * rise;
  vAlpha = vec2(l0.z * seen(level0.y), l1.z * seen(level1.y)) - taken();
  vLit = vec2(1.0);
  vCoat0 = vCoat1 = vec4(0.0);
  if (u.pic2.x + u.pic3.x > 0.0) {
    vec2 field;  // (from the front there is no time for its lines to stand in)
    marksAt(r0.xyz, at, vLit.x, vCoat0, field);
    marksAt(r1.xyz, at, vLit.y, vCoat1, field);
  }
  // A pixel larger: on a flank that is as much as the rows rise within a pixel across.
  float wide = u.xf.x * u.R0.w, px = 1.0 / (2.0 * u.size.w * u.xf.y * u.R1.w), before = wide * (F - acrossAt(float(c0))), after = wide * (acrossAt(float(c1)) - F);  // (px to the points beside it)
  float a0 = rowAt(float(c0)), a1 = rowAt(float(c1));
  vec2 next = vec2(rowLevelAt(r0.xyz, a1).x, rowLevelAt(r1.xyz, a1).x) * rise;
  vec2 h0 = mix(vHeight, vec2(rowLevelAt(r0.xyz, a0).x, rowLevelAt(r1.xyz, a0).x) * rise, 1.0 / max(before, 1.0)), h1 = mix(vHeight, next, 1.0 / max(after, 1.0));
  vec2 slope = (next - vHeight) / max(after, 1e-3);
  vColumn = vec4(mod(l0.x, u.pic0.y), l1.x - l0.x, px, max(after, 1e-3) / max(a1 - at, 1e-6));
  vEdge = vec3(1.0 / sqrt(slope * slope + px * px), u.pic2.y > 0.0 ? nearestRule(at) : -1e6);
  vec2 low = min(vHeight, min(h0, h1)), high = max(vHeight, max(h0, h1));
  float top = max(high.x, high.y) + px, foot = max(min(low.x, low.y) - px, 0.0);
  // … but not where it is so see-through that not one step of 255 is left of it: from its lower row up to there, or all of it.
  const float least = 0.002;
  bool up = vHeight.y > vHeight.x;
  vec2 a = up ? vAlpha : vAlpha.yx, h = up ? vHeight : vHeight.yx;  // (the lower row's, the higher one's)
  if (max(a.x, a.y) <= least) foot = top;
  else if (a.x < least) foot = max(foot, mix(h.x, h.y, (least - a.x) / (a.y - a.x)) - px);
  vAt = vec3((gl_VertexIndex & 1) == 0 ? foot : top, at, shadeRow(at));
  vec2 to;
  float z, w;
  project(F, heightOf(vAt.x), r1.w, to, z, w);
  gl_Position = vec4(ndc(to) * w, z, w);
}
