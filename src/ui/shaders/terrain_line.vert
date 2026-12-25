#version 450
#extension GL_GOOGLE_include_directive : require
// VS.0: the terrain's curves (a solid terrain's leading edge, every row of a wireframe): one quad per segment, grown by
// the stroke's half width all round; the fragment stage draws the round-capped segment inside it. One instance a row.
#include "terrain_common.glsl"
#include "terrain_vertex.glsl"

layout(location = 0) out vec2 vPos;             // target px
layout(location = 1) out vec2 vAge;             // age 0..1, fade; of the front wall's: how strong it is there, 1 at the curve … 0 at the floor
layout(location = 2) flat out vec4 vSeg;        // this segment's ends (px)
layout(location = 3) flat out vec4 vNeighbours; // the previous segment's start, the next one's end
layout(location = 4) flat out vec4 vEnds;       // (frequency, level) at both ends
layout(location = 5) flat out vec4 vCurve;      // VS.10, mode 1: its colour
layout(location = 6) flat out vec2 vWidth;      // half its width (px), its halo
layout(location = 7) out vec4 vCoat;            // its coat's colour times its strength, its strength (its own: the second below 0; one of its slot's cells: 2, and just the colour)

// TerrainCurve::coat
float ownAt(vec3 s, float coat, float i) {
  if (coat > -0.5) return 1.0;
  if (coat > -1.5) return restAt(s, rowAt(i));
  if (coat < -2.5) return 1.0;
  float lit;
  vec4 none;
  vec2 field;
  marksAt(s, rowAt(i), lit, none, field);
  return lit;
}
vec4 coatOf(vec3 s, float slot, float i) {
  if (slot < -2.5) return vec4(colourAt(s, rowAt(i)), 2.0);
  if (slot < 0.0) return vec4(0.0, 0.0, 0.0, -1.0);
  float lit;
  vec4 coat;
  vec2 field;
  marksAt(vec3(slot, slot, 0.0), rowAt(i), lit, coat, field);
  return coat;
}
vec2 linePoint(vec4 r0, int i, out float level, out float depth) {
  i = clamp(i, 0, N - 1);
  vec2 px;
  float z, w, F = 2.0 * float(i) / float(N - 1) - 1.0;
  if (pc.mode != 0) {
    level = rowLevelAt(r0.xyz, rowAt(float(i))).x;
    F = acrossAt(float(i));
  } else {
    level = levelAt(r0.xyz, i);
  }
  project(F, heightOf(level), r0.w, px, z, w);
  depth = z / w;
  return px;
}

void main() {
  int i = gl_VertexIndex / 6, v = gl_VertexIndex - i * 6;
  vec4 r0 = rows[2 * (pc.row + gl_InstanceIndex)];
  float grown = u.line.x;
  vCurve = vec4(0.0);
  vWidth = vec2(0.0);
  vCoat = vec4(0.0, 0.0, 0.0, -1.0);
  float to = -1.0, coat = -1.0;
  if (pc.mode != 0) {  // a curve of the front wall: slot, fill, half width, halo; colour; the slot its fill ends at, its coat's
    int at = 4 * int(u.pic2.w) + 3 * gl_InstanceIndex;
    vec4 c = rows[at];
    to = rows[at + 2].x;
    coat = rows[at + 2].y;
    r0 = vec4(c.x, c.x, 0.0, u.line2.z);
    vCurve = rows[at + 1];
    vWidth = c.zw;
    grown = (c.w > 0.0 ? 3.0 * c.z : c.z) + 1.0;
    if (pc.mode == 2) {  // under it, from the curve to the floor
      bool next = v == 1 || v == 2 || v == 4, foot = v == 2 || v == 4 || v == 5;
      int k = i + (next ? 1 : 0);
      float level, z, w;
      vPos = linePoint(foot && to >= 0.0 ? vec4(to, to, r0.zw) : r0, k, level, z);
      if (foot && to < 0.0) project(acrossAt(float(k)), -u.size.w, r0.w, vPos, z, w), z /= w;
      vAge = vec2(ownAt(r0.xyz, coat, float(k)), to >= 0.0 ? foot ? 1.0 : 0.45 : foot ? 0.0 : 1.0);
      vCoat = coatOf(r0.xyz, coat, float(k));
      vWidth = vec2(c.y, 0.0);
      vSeg = vNeighbours = vEnds = vec4(0.0);
      gl_Position = c.y > 0.0 ? vec4(ndc(vPos), z, 1.0) : vec4(2.0, 2.0, 0.0, 1.0);
      return;
    }
  }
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
  vPos = (far ? b + d * grown : a - d * grown) + vec2(-d.y, d.x) * side * grown;
  float age = ageOf(r0.w);
  float end = float(i + (far ? 1 : 0));
  vAge = pc.mode == 1 ? vec2(ownAt(r0.xyz, coat, end), 1.0) : vec2(age, fadeOf(age));
  if (pc.mode == 1) vCoat = coatOf(r0.xyz, coat, end);
  gl_Position = vec4(ndc(vPos), far ? z1 : z0, 1.0);
}
