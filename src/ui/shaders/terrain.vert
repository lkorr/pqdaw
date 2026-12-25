#version 450
#extension GL_GOOGLE_include_directive : require
// VS.0: the terrain's surface. One instance per triangle strip; no vertex buffer.
//   mode 0  the strip between rows row + instance and the next, with the side walls: four more columns, at either side
//           the edge point again with the wall's normal, then the floor below it. As part of the strip, far wall,
//           surface and near wall come in painter's order once the columns run far to near (flip).
//   mode 1  an end face: a row's curve down to the floor.
#include "terrain_common.glsl"
#include "terrain_vertex.glsl"

layout(location = 0) out vec3 vNormal;
layout(location = 1) out vec4 vShade;  // frequency 0..1 (a picture's: the row its colour is read at), level 0..1, foot (1 at the floor), fade
layout(location = 2) flat out int vTop;  // the winding of a triangle whose top is seen: 1 front, -1 back; 0: a wall
layout(location = 3) out vec4 vPicture;  // VS.10: the picture's column and row, the bar, lit
layout(location = 4) out vec4 vCoat;     // its colour times its strength, its strength
layout(location = 6) out vec2 vField;    // VS.17
layout(location = 7) out float vOver;    // VS.25: dB of the sheet above it
layout(location = 5) flat out vec3 vNear;  // the rule nearest to it, the picture's row (of a triangle, which spans about one row); the lines of its part
layout(location = 8) out vec3 vSlope;    // VS.30: the colour of the cell its height comes from

void main() {
  int cols = pc.mode == 0 ? N + 4 : N;
  int c = gl_VertexIndex / 2, side = gl_VertexIndex & 1;
  if (pc.flip != 0) c = cols - 1 - c;
  int row = pc.row + gl_InstanceIndex + (pc.mode == 0 ? side : 0);
  vec4 r0 = rows[2 * row], r1 = rows[2 * row + 1];
  int i = pc.mode == 0 ? clamp(c - 2, 0, N - 1) : c;
  float f = float(i) / float(N - 1), F = 2.0 * f - 1.0, T = r0.w;
  bool pic = pictured();
  vec4 look = pic ? lookOf(row) : vec4(0.0, 1.0, 1.0, 0.0);
  float at = pic ? rowAt(float(i)) : 0.0;
  if (pic) F = acrossAt(float(i));
  vec2 high = pic ? rowLevelAt(r0.xyz, at) : vec2(levelAt(r0.xyz, i));
  float level = high.x, H = heightOf(level * look.y), foot = 0.0;
  float lit = 1.0;
  vCoat = vec4(0.0);
  vOver = pic && u.sheet0.w * u.sheet3.z > 0.0 ? gainAt(r0.xyz, at) : 0.0;
  vField = vec2(0.0);
  vSlope = pic && u.pic3.w > 0.0 ? rowSlopeAt(r0.xyz, at) : vec3(0.0);
  if (pic && u.pic2.x + u.pic3.x + u.field.x > 0.0) marksAt(r0.xyz, at, lit, vCoat, vField);
  vPicture = pic ? vec4(look.x, at, look.w, lit) : vec4(0.0);
  vNear = vec3(pic && pc.mode == 0 && u.pic2.y > 0.0 ? nearestRule(at) : -1e6, pic ? partOf(row) : vec2(0.0));
  vTop = 0;
  if (pc.mode == 1) {
    vNormal = vec3(0.0, 0.0, T > 0.9999 ? 1.0 : -1.0);
    if (side == 1) { H = -u.size.w; foot = 1.0; }
  } else if (c < 2 || c > N + 1) {
    vNormal = vec3(c < 2 ? -1.0 : 1.0, 0.0, 0.0);
    if (c == 0 || c == N + 3) { H = -u.size.w; foot = 1.0; }
  } else if (pic) {
    // The slope over at least a row to either side (closer in, the points lie closer than what they show).
    float per = float(N - 1) / (u.pic0.w - u.pic0.z), by = max(1.0, per), i0 = max(float(i) - by, 0.0), i1 = min(float(i) + by, float(N - 1));
    float dF = (heightOf(rowLevelAt(r0.xyz, rowAt(i1)).x * look.y) - heightOf(rowLevelAt(r0.xyz, rowAt(i0)).x * look.y)) / (acrossAt(i1) - acrossAt(i0));
    float dT = (H - heightOf(rowLevelAt(r1.xyz, at).x * look.y)) * r1.w;
    if (u.pic3.w > 0.0) {  // VS.30: the slope to both sides; and the steeper it is the less the light makes of it
      int next = row + 1;
      vec4 n0 = next < int(u.pic2.w) ? rows[2 * next] : vec4(0.0), n1 = next < int(u.pic2.w) ? rows[2 * next + 1] : vec4(0.0);
      if (n1.w > 0.0) {
        float dN = (heightOf(rowLevelAt(n0.xyz, at).x * look.y) - H) * n1.w;
        dT = r1.w > 0.0 ? mix(dT, 0.5 * (dT + dN), u.pic3.w) : mix(dT, dN, u.pic3.w);
      }
      float softer = 1.0 / (1.0 + 0.35 * u.pic3.w * length(vec2(dF, dT)));
      dF *= softer, dT *= softer;
    }
    vNormal = vec3(-dF, 1.0, -dT);
    vTop = pc.flip == 0 ? 1 : -1;  // (its rows always run oldest to newest)
  } else {
    int i0 = max(i - 1, 0), i1 = min(i + 1, N - 1);
    float dF = (heightOf(levelAt(r0.xyz, i1)) - heightOf(levelAt(r0.xyz, i0))) * float(N - 1) / (2.0 * float(i1 - i0));
    float dT = (H - heightOf(levelAt(r1.xyz, i))) * r1.w;
    vNormal = vec3(-dF, 1.0, -dT);
    int first = pc.row + gl_InstanceIndex;
    vTop = (rows[2 * first + 2].w > rows[2 * first].w) == (pc.flip == 0) ? 1 : -1;
  }
  if (pic) vNormal = vec3(dot(u.R0.xyz, vNormal), dot(u.R1.xyz, vNormal), dot(u.R2.xyz, vNormal));
  vShade = vec4(pic ? shadeRow(at) : f, level, foot, pic ? look.z * (pc.mode == 0 ? seen(high.y) : 1.0) : fadeOf(ageOf(T)));
  vec2 px;
  float z, w;
  project(F, H, T, px, z, w);
  gl_Position = vec4(ndc(px) * w, z, w);
}
