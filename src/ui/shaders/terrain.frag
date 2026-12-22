#version 450
#extension GL_GOOGLE_include_directive : require
// VS.0: the terrain's colour and light, per pixel. Premultiplied alpha.
#include "terrain_common.glsl"

layout(set = 0, binding = 1) uniform sampler2D palette;

layout(location = 0) in vec3 vNormal;
layout(location = 1) in vec4 vShade;
layout(location = 2) flat in int vTop;
layout(location = 0) out vec4 outColor;

void main() {
  float level = vShade.y;
  vec3 base = texture(palette, (vec2(level, vShade.x) * 63.0 + 0.5) / 64.0).rgb;
  // A fixed key light, up-left-front in view space. A face turned away from the viewer is lit from behind and dimmed,
  // so the underside never mirrors the top. Which side is seen is the triangle's to say: along a crest the interpolated
  // normal tips over a pixel before the surface does, and judged by it every crest had a dark, ragged line. Loud areas
  // blend toward full-bright emissive.
  vec3 n = normalize(vec3(dot(u.R0.xyz, vNormal), dot(u.R1.xyz, vNormal), dot(u.R2.xyz, vNormal)));
  bool behind = vTop == 0 ? n.z < 0.0 : gl_FrontFacing != (vTop > 0);
  if (behind) n = -n;
  n = normalize(vec3(n.xy, max(n.z, 1e-3)));
  float lit = (0.35 + 0.75 * max(0.0, dot(n, vec3(-0.38, 0.62, 0.69)))) * (behind ? 1.0 - 0.45 * u.look.x : 1.0);
  lit = 1.0 + (lit - 1.0) * u.look.x;
  lit += (u.look.y - lit) * level * level;
  vec3 col = lit >= 1.0 ? mix(base, vec3(1.0), min(1.0, lit - 1.0)) : base * lit;
  col = mix(col, base * 0.10, vShade.z);
  float a = vShade.w * (pc.mode == 1 ? u.look.z : 1.0);
  outColor = vec4(col * a, a);
}
