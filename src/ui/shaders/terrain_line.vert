#version 450
#extension GL_GOOGLE_include_directive : require
// VS.0: the terrain's curves (a solid terrain's leading edge, every row of a wireframe): one quad per segment, grown by
// the stroke's half width all round; the fragment stage draws the round-capped segment inside it. One instance a row.
#include "terrain_common.glsl"
#include "terrain_vertex.glsl"

layout(location = 0) out vec2 vPos;             // target px
layout(location = 1) out vec2 vAge;             // age 0..1, fade
layout(location = 2) flat out vec4 vSeg;        // this segment's ends (px)
layout(location = 3) flat out vec4 vNeighbours; // the previous segment's start, the next one's end
layout(location = 4) flat out vec4 vEnds;       // (frequency, level) at both ends

vec2 linePoint(vec4 r0, int i, out float level, out float depth) {
  i = clamp(i, 0, N - 1);
  level = levelAt(r0.xyz, i);
  vec2 px;
  float z, w;
  project(2.0 * float(i) / float(N - 1) - 1.0, heightOf(level), r0.w, px, z, w);
  depth = z / w;
  return px;
}

void main() {
  int i = gl_VertexIndex / 6, v = gl_VertexIndex - i * 6;
  vec4 r0 = rows[2 * (pc.row + gl_InstanceIndex)];
  float l0, l1, l2, z0, z1, z2;
  vec2 a = linePoint(r0, i, l0, z0), b = linePoint(r0, i + 1, l1, z1);
  vSeg = vec4(a, b);
  vNeighbours = vec4(linePoint(r0, i - 1, l2, z2), linePoint(r0, i + 2, l2, z2));
  vEnds = vec4(float(i) / float(N - 1), l0, float(i + 1) / float(N - 1), l1);
  vec2 d = b - a;
  float len = length(d);
  d = len > 1e-4 ? d / len : vec2(1.0, 0.0);
  bool far = v == 1 || v == 2 || v == 4;
  float side = v == 0 || v == 1 || v == 3 ? 1.0 : -1.0;
  vPos = (far ? b + d * u.line.x : a - d * u.line.x) + vec2(-d.y, d.x) * side * u.line.x;
  float age = ageOf(r0.w);
  vAge = vec2(age, fadeOf(age));
  gl_Position = vec4(ndc(vPos), far ? z1 : z0, 1.0);
}
