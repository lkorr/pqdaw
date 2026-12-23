#version 450
#extension GL_GOOGLE_include_directive : require
// VS.0: the terrain's colour and light, per pixel. Premultiplied alpha.
#include "terrain_common.glsl"

layout(set = 0, binding = 1) uniform sampler2D palette;

layout(location = 0) in vec3 vNormal;
layout(location = 1) in vec4 vShade;
layout(location = 2) flat in int vTop;
layout(location = 3) in vec4 vPicture;  // VS.10: the picture's column and row, the bar, lit
layout(location = 4) in vec4 vCoat;     // its colour times its strength, its strength
layout(location = 0) out vec4 outColor;

// VS.10: the picture on its ground. Where a pixel spans more than two of its columns, the mean of what it spans (one column
// picked out of several flickers when time moves).
vec3 pictureAt(vec2 p, float span) {
  int n = int(clamp(ceil(0.5 * span), 1.0, 8.0));
  vec4 c = vec4(0.0);
  for (int k = 0; k < n; ++k) {
    float x = p.x + ((float(k) + 0.5) / float(n) - 0.5) * span * (n > 1 ? 1.0 : 0.0);
    c += textureLod(palette, vec2(p.y / u.pic0.x, (mod(x, u.pic0.y) + 1.0) / (u.pic0.y + 2.0)), 0.0);
  }
  c /= float(n);
  float most = max(c.r, max(c.g, c.b));
  if (u.level.x > 0.0 && most > 0.0) c.rgb *= mix(1.0, min(3.0, pow(most, -0.42)), u.level.x);
  return c.rgb + u.ground.rgb * (1.0 - c.a);
}
float lineAt(float d, float per) { return clamp(1.0 - abs(d) / max(per, 1e-6), 0.0, 1.0); }  // 1 px wide

void main() {
  float level = vShade.y;
  bool pic = pictured();
  vec2 per = pic ? fwidth(vPicture.xy) : vec2(0.0);
  // (The front wall is a cut through the ground: what sounds there now has curves of its own, and may not be in the picture yet.)
  bool cut = pic && pc.mode == 1 && pc.row == int(u.line2.w);
  vec3 base = cut ? u.ground.rgb : pic ? pictureAt(vPicture.xy, per.x) : texture(palette, (vec2(level, vShade.x) * 63.0 + 0.5) / 64.0).rgb;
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
  if (pic && u.pic3.x > 0.0 && vCoat.a > 0.002) {  // a coat: as bright as what is under it, and a little glow of its own
    vec3 c = vCoat.rgb / vCoat.a;
    float most = max(col.r, max(col.g, col.b));
    col = mix(col, c * (0.10 + 0.95 * most), u.pic3.x * vCoat.a);
  }
  if (pic && vTop != 0) {  // what lies on the surface: the rules, the bars, the edge of the lit patch
    float rule = 0.0, barPer = fwidth(vPicture.z), litPer = fwidth(vPicture.w);
    for (int k = 0; k < 16; ++k) {
      float r = u.rules[k / 4][k % 4];
      if (r >= 0.0) rule = max(rule, lineAt(vPicture.y - r, per.y));
    }
    float bar = lineAt(fract(vPicture.z + 0.5) - 0.5, barPer) * clamp(1.5 - 6.0 * barPer, 0.0, 1.0);
    col = mix(col, vec3(1.0), max(rule * u.pic2.y, bar * u.pic2.z));
    if (u.pic2.x > 0.0) {
      col *= 1.0 - u.pic2.x * (1.0 - smoothstep(0.25, 0.75, vPicture.w));
      if (litPer > 1e-5) col = mix(col, vec3(1.0), 0.75 * lineAt(vPicture.w - 0.5, 1.2 * litPer) * u.pic2.x);
    }
  }
  float a = vShade.w * (pc.mode == 1 ? u.look.z : 1.0);
  if (pic) a = max(0.0, a - 0.012 * u.level.y);  // (hundreds of rows less than 3 of 255 strong: their rounding would add up to a tint)
  outColor = vec4(col * a, a);
}
