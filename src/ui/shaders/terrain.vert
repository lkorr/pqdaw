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
layout(location = 1) out vec4 vShade;  // frequency 0..1, level 0..1, foot (1 at the floor), fade
layout(location = 2) flat out int vTop;  // the winding of a triangle whose top is seen: 1 front, -1 back; 0: a wall

void main() {
  int cols = pc.mode == 0 ? N + 4 : N;
  int c = gl_VertexIndex / 2, side = gl_VertexIndex & 1;
  if (pc.flip != 0) c = cols - 1 - c;
  int row = pc.row + gl_InstanceIndex + (pc.mode == 0 ? side : 0);
  vec4 r0 = rows[2 * row], r1 = rows[2 * row + 1];
  int i = pc.mode == 0 ? clamp(c - 2, 0, N - 1) : c;
  float f = float(i) / float(N - 1), F = 2.0 * f - 1.0, T = r0.w;
  float level = levelAt(r0.xyz, i), H = heightOf(level), foot = 0.0;
  vTop = 0;
  if (pc.mode == 1) {
    vNormal = vec3(0.0, 0.0, T > 0.9999 ? 1.0 : -1.0);
    if (side == 1) { H = -u.size.w; foot = 1.0; }
  } else if (c < 2 || c > N + 1) {
    vNormal = vec3(c < 2 ? -1.0 : 1.0, 0.0, 0.0);
    if (c == 0 || c == N + 3) { H = -u.size.w; foot = 1.0; }
  } else {
    int i0 = max(i - 1, 0), i1 = min(i + 1, N - 1);
    float dF = (heightOf(levelAt(r0.xyz, i1)) - heightOf(levelAt(r0.xyz, i0))) * float(N - 1) / (2.0 * float(i1 - i0));
    float dT = (H - heightOf(levelAt(r1.xyz, i))) * r1.w;
    vNormal = vec3(-dF, 1.0, -dT);
    int first = pc.row + gl_InstanceIndex;
    vTop = (rows[2 * first + 2].w > rows[2 * first].w) == (pc.flip == 0) ? 1 : -1;
  }
  vShade = vec4(f, level, foot, fadeOf(ageOf(T)));
  vec2 px;
  float z, w;
  project(F, H, T, px, z, w);
  gl_Position = vec4(ndc(px) * w, z, w);
}
