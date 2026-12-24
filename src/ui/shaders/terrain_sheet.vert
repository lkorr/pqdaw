#version 450
#extension GL_GOOGLE_include_directive : require
// VS.25: the see-through sheet over a pictured terrain (ui::TerrainSheet): the terrain's rows at the height of the sheet's dB.
//   mode 0  the strip between rows row + instance and the next
//   mode 1  a curtain: from the sheet to 0 dB, at one moment; `row`: where its TerrainRow is in the buffer (vec4s)
#include "terrain_common.glsl"
#include "terrain_vertex.glsl"

layout(location = 0) out vec3 vNormal;
layout(location = 1) out vec4 vAt;    // dB, the picture's row, the bar (of a curtain: how much there is of it), how strong the terrain is there
layout(location = 2) out vec3 vEdge;  // 0 … 1 across, T; of a curtain: 1 at the sheet … 0 at 0 dB

float heightAt(float db) {
  float way = abs(db) * u.sheet0.y, more = max(way - u.sheet0.z, 0.0), room = db < 0.0 ? u.sheet5.y : u.sheet5.x;
  return u.sheet0.x + sign(db) * (min(way, u.sheet0.z) + room * more / (room + more));
}

void main() {
  int c = gl_VertexIndex / 2, side = gl_VertexIndex & 1;
  if (pc.flip != 0) c = N - 1 - c;
  int row = pc.row + gl_InstanceIndex + side;
  vec4 r0 = pc.mode == 0 ? rows[2 * row] : rows[pc.row], look = pc.mode == 0 ? lookOf(row) : vec4(0.0, 1.0, rows[pc.row + 1].xy);
  float at = rowAt(float(c)), F = acrossAt(float(c)), db = gainAt(r0.xyz, at), H = heightAt(db);
  vEdge = vec3(float(c) / float(N - 1), r0.w, 1.0);
  vNormal = vec3(0.0, 1.0, 0.0);
  if (pc.mode == 0) {
    vec4 r1 = rows[2 * row + 1];
    float by = max(1.0, float(N - 1) / (u.pic0.w - u.pic0.z)), i0 = max(float(c) - by, 0.0), i1 = min(float(c) + by, float(N - 1));
    float dF = (heightAt(gainAt(r0.xyz, rowAt(i1))) - heightAt(gainAt(r0.xyz, rowAt(i0)))) / (acrossAt(i1) - acrossAt(i0));
    vNormal = vec3(-dF, 1.0, -(H - heightAt(gainAt(r1.xyz, at))) * r1.w);
  } else if (side == 1) {
    H = u.sheet0.x;
    vEdge.z = 0.0;
  }
  vNormal = vec3(dot(u.R0.xyz, vNormal), dot(u.R1.xyz, vNormal), dot(u.R2.xyz, vNormal));
  vAt = vec4(db, at, look.w, look.z);
  vec2 px;
  float z, w;
  project(F, H, r0.w, px, z, w);
  gl_Position = vec4(ndc(px) * w, z, w);
}
