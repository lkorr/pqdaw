#version 450
#extension GL_GOOGLE_include_directive : require
// VS.25: the sheet's surface and what is drawn on it, per pixel. Premultiplied alpha.
#include "terrain_common.glsl"

layout(location = 0) in vec3 vNormal;
layout(location = 1) in vec4 vAt;
layout(location = 2) in vec3 vEdge;
layout(location = 0) out vec4 outColor;

float lineOf(float d, float per, float px) { return clamp(0.5 * px + 0.5 - abs(d) / max(per, 1e-6), 0.0, 1.0); }
// A line wherever x passes a whole number; none left where they lie closer than a few pixels.
float gridOf(float x, float px) {
  float per = fwidth(x);
  return lineOf(fract(x + 0.5) - 0.5, per, px) * clamp(1.4 - 5.0 * per, 0.0, 1.0);
}
vec4 over(vec4 a, vec4 b) { return a + b * (1.0 - a.a); }
vec4 inked(vec3 c, float a) { return vec4(c * a, a); }

void main() {
  // (Older than now it fades more slowly than the land; before now it is as faint as the land there.)
  float db = vAt.x, much = muchOf(db), all = (vEdge.y > u.line2.z ? vAt.w : pow(vAt.w, 0.6)) * u.sheet0.w, px = u.sheet3.w;
  vec3 of = db < 0.0 ? u.sheetBelow.rgb : u.sheetAbove.rgb, tint = mix(u.sheetFlat.rgb, of, smoothstep(0.0, 0.3, much));
  if (pc.mode == 1) {
    outColor = inked(of, u.sheet3.y * much * mix(0.25, 1.0, vEdge.z * vEdge.z) * all);
    return;
  }
  vec3 n = normalize(vNormal);
  if (n.z < 0.0) n = -n;
  // Light from the upper left, as on the land; more of it where it is seen edge-on: a hill has a rim against what lies behind it.
  float light = 0.62 + 0.62 * max(0.0, dot(n, vec3(-0.38, 0.62, 0.69))), rim = pow(1.0 - clamp(n.z, 0.0, 1.0), 2.0);
  float haze = hazeOf(db);
  vec4 c = inked(min(tint * light, vec3(1.0)), clamp((u.sheet1.x + u.sheet1.y * rim) * haze, 0.0, 1.0));
  float bar = vAt.z * u.sheet4.y;
  float along = gridOf(vAt.y * u.sheet4.x, px) * mix(u.sheet2.x, u.sheet2.y, much), across = max(gridOf(bar, px), gridOf(bar + 0.5, px) * u.sheet3.x) * mix(u.sheet2.z, u.sheet2.w, much);
  float line = max(along, across);
  float edge = min(vEdge.x, 1.0 - vEdge.x), end = min(vEdge.y - u.sheetAbove.w, u.sheetBelow.w - vEdge.y);
  line = max(line, max(lineOf(edge, fwidth(vEdge.x), px), lineOf(end, fwidth(vEdge.y), px)) * mix(u.sheet4.z, u.sheet4.w, much));
  c = over(inked(mix(tint, vec3(1.0), 0.25), line), c);
  outColor = c * all;
}
