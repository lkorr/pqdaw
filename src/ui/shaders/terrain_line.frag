#version 450
#extension GL_GOOGLE_include_directive : require
// VS.0: one segment of a terrain's curve: the halo (three layers), the body, the bright core. Premultiplied alpha.
#include "terrain_common.glsl"

layout(set = 0, binding = 1) uniform sampler2D palette;

layout(location = 0) in vec2 vPos;
layout(location = 1) in vec2 vAge;
layout(location = 2) flat in vec4 vSeg;
layout(location = 3) flat in vec4 vNeighbours;
layout(location = 4) flat in vec4 vEnds;
layout(location = 5) flat in vec4 vCurve;
layout(location = 6) flat in vec2 vWidth;
layout(location = 7) in vec4 vCoat;
layout(location = 0) out vec4 outColor;

vec4 over(vec4 dst, vec3 c, float a) { return vec4(c * a, a) + dst * (1.0 - a); }
// x: the distance from p to the segment ab, y: how far along it the nearest point is.
vec2 segment(vec2 p, vec2 a, vec2 b) {
  vec2 d = b - a;
  float t = clamp(dot(p - a, d) / max(dot(d, d), 1e-8), 0.0, 1.0);
  return vec2(length(p - a - d * t), t);
}

void main() {
  // VS.10: a curve of the front wall, in its own colour or in its coat's
  vec4 own = vCoat.a < 0.0 ? vec4(vCurve.rgb, vCurve.a * vAge.x) : vCoat.a > 1.5 ? vec4(vCoat.rgb, vCurve.a) : vec4(mix(vCoat.rgb / max(vCoat.a, 1e-4), vCurve.rgb, 0.35), vCurve.a * vCoat.a);
  if (pc.mode == 2) {  // what is under it
    outColor = vec4(own.rgb, 1.0) * (own.a * vWidth.x * vAge.y);
    return;
  }
  vec2 s = segment(vPos, vSeg.xy, vSeg.zw);
  float d = s.x;
  // Around a joint the pixel belongs to whichever segment is nearer: a translucent line shows no bead where two overlap.
  // (Clear instead of discarded: a stroke writes no depth, and `discard` needs a device feature here.)
  outColor = vec4(0.0);
  if (vEnds.x > 0.0 && segment(vPos, vNeighbours.xy, vSeg.xy).x <= d) return;
  if (vEnds.z < 1.0 && segment(vPos, vSeg.zw, vNeighbours.zw).x < d) return;
  if (pc.mode == 1) {  // its halo a soft one
    float halo = vWidth.y * clamp(1.0 - (d - vWidth.x) / max(2.0 * vWidth.x, 1e-3), 0.0, 1.0);
    outColor = over(vec4(own.rgb * halo, halo), own.rgb, clamp(vWidth.x - d + 0.5, 0.0, 1.0));
    outColor *= own.a * smoothstep(0.0, 0.02, mix(vEnds.y, vEnds.w, s.y));
    return;
  }
  vec2 fl = mix(vEnds.xy, vEnds.zw, s.y);
  float level = fl.y;
  vec3 base = texture(palette, (vec2(level, fl.x) * 63.0 + 0.5) / 64.0).rgb;
  vec4 c = vec4(0.0);
  if (vAge.x <= u.glow.w) {
    vec3 hw = vec3(3.0, 1.75, 1.0) * u.line.w;
    vec3 a = clamp(hw - d + 0.5, 0.0, 1.0) * u.glow.xyz * (0.15 + 0.85 * level * level * level);
    c = over(over(over(c, base, a.x), base, a.y), base, a.z);
  }
  if (u.line.y > 0.0) c = over(c, base, clamp(u.line.y - d + 0.5, 0.0, 1.0));
  c = over(c, mix(base, vec3(1.0), u.line2.x + u.line2.y * level), clamp(u.line.z - d + 0.5, 0.0, 1.0));
  outColor = c * vAge.y * u.look.w;
}
